#include "pch.h"

#include "settings_presenter_controls.h"
#include "widgets_page_presenter.h"
#include "data/data_paths.h"
#include "ui/render/icon_font_glyphs.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <limits>
#include <utility>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxcp = winrt::Microsoft::UI::Xaml::Controls::Primitives;
namespace muxd = winrt::Microsoft::UI::Xaml::Documents;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace wad = winrt::Windows::ApplicationModel::DataTransfer;

namespace
{

enum class PackageFilter : std::uint8_t
{
    All,
    Installed,
    Disabled,
    Included,
    Historical,
    Development,
};

struct SettingsCard
{
    muxc::Border root{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::StackPanel heading{nullptr};
    muxc::TextBlock title{nullptr};
    muxc::TextBlock description{nullptr};
};

void InitializeCard(
    SettingsCard& card,
    const mux::Style& style,
    const muxc::StackPanel& page)
{
    card.root = muxc::Border{};
    card.content = muxc::StackPanel{};
    card.content.Spacing(10.0);
    card.content.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    card.title = muxc::TextBlock{};
    presenter_controls::StyleSettingsSectionHeading(card.title);
    card.description = muxc::TextBlock{};
    card.description.Opacity(0.72);
    card.description.FontSize(12);
    card.description.TextWrapping(mux::TextWrapping::Wrap);
    card.heading = muxc::StackPanel{};
    card.heading.Spacing(4.0);
    card.heading.Children().Append(card.title);
    card.content.Children().Append(card.description);
    presenter_controls::InitializeSettingsGroup(card.root, card.heading, card.content, style, true);
    page.Children().Append(card.root);
}

void StretchExpanderBody(
    const muxc::Expander& expander,
    const mux::FrameworkElement& body)
{
    const auto weakBody = winrt::make_weak(body);
    expander.SizeChanged(
        [weakBody](const auto& sender, const mux::SizeChangedEventArgs& args) {
            if (const auto currentBody = weakBody.get())
            {
                // The WinUI Expander template contributes 16 DIP of padding
                // on each side. Pinning the body to the remaining width keeps
                // action rows aligned with the full card instead of letting a
                // desired-width StackPanel appear centered.
                const auto border = sender.template as<muxc::Expander>().BorderThickness();
                currentBody.Width(std::max(0.0,
                    static_cast<double>(args.NewSize().Width) - 32.0 - border.Left - border.Right));
            }
        });
}

// Each package remains one object surface; disclosures are subordinate rows.
void AppendPackageDisclosure(const muxc::StackPanel& body, const muxc::Expander& expander)
{
    presenter_controls::StyleInlineSettingsExpander(expander);
    muxc::Border divider;
    divider.BorderThickness({0, 1, 0, 0});
    if (const auto app = mux::Application::Current())
        if (const auto brush = app.Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")))
            divider.BorderBrush(brush.as<muxm::Brush>());
    divider.Child(expander);
    body.Children().Append(divider);
}

void SetAutomation(
    const mux::DependencyObject& element,
    std::wstring_view name,
    std::wstring_view help = {})
{
    muxa::AutomationProperties::SetName(element, std::wstring(name));
    muxa::AutomationProperties::SetHelpText(element, std::wstring(help));
}

void SetCenteredButtonText(const muxc::ContentControl& button, std::wstring text)
{
    muxc::TextBlock label;
    label.Text(std::move(text));
    label.TextWrapping(mux::TextWrapping::Wrap);
    label.TextAlignment(mux::TextAlignment::Center);
    button.Content(label);
}

void UpdatePackageInlineMetrics(const muxc::RichTextBlock& row)
{
    if (row.Blocks().Size() != 1) return;
    const auto paragraph = row.Blocks().GetAt(0).as<muxd::Paragraph>();
    double height = 0.0, descent = 0.0;
    for (const auto& element : paragraph.Inlines())
    {
        const auto container = element.try_as<muxd::InlineUIContainer>();
        if (!container) continue;
        const auto tag = container.Child().as<muxc::Border>();
        if (tag.ActualHeight() <= 0.0) continue;
        const auto label = tag.Child().as<muxc::TextBlock>();
        const auto baseline = label.TransformToVisual(tag).TransformPoint(
            {0.0f, static_cast<float>(label.BaselineOffset())});
        const double belowBaseline = std::max(0.0, tag.ActualHeight() - baseline.Y);
        height = std::max(height, tag.ActualHeight());
        descent = std::max(descent, belowBaseline);
        if (std::abs(tag.Margin().Bottom + belowBaseline) > 0.05)
            tag.Margin({0.0, 0.0, 6.0, -belowBaseline});
    }
    // Use attached, arranged font metrics. An unattached label can still use
    // fallback metrics and under-report the final badge height and descent.
    double lineHeight = height > 0.0 ? height + 4.0 : 0.0;
    if (height > 0.0)
    {
        for (const auto& element : paragraph.Inlines())
        {
            const auto run = element.try_as<muxd::Run>();
            if (!run || run.Text().empty()) continue;
            const auto bounds = run.ContentStart().GetCharacterRect(muxd::LogicalDirection::Forward);
            if (bounds.Height > 0.0f && bounds.Y <= row.BaselineOffset())
                lineHeight = std::max(lineHeight, descent + row.BaselineOffset() - bounds.Y + 4.0);
        }
    }
    // MaxHeight reserves the minimum height on the first line as well.
    // BaselineToBaseline excludes its first-line leading from the line box.
    const auto strategy = mux::LineStackingStrategy::MaxHeight;
    if (row.LineStackingStrategy() != strategy) row.LineStackingStrategy(strategy);
    if (std::abs(row.LineHeight() - lineHeight) > 0.05) row.LineHeight(lineHeight);
    if (std::abs(row.Padding().Bottom - descent) > 0.05)
        row.Padding({0.0, 0.0, 0.0, descent});
}

struct PackageInlineMetricsRefresh : std::enable_shared_from_this<PackageInlineMetricsRefresh>
{
    explicit PackageInlineMetricsRefresh(const muxc::RichTextBlock& value)
        : row(winrt::make_weak(value)) {}

    void Queue()
    {
        const auto current = row.get();
        if (pending || !current) return;
        pending = true;
        const auto self = shared_from_this();
        if (!current.DispatcherQueue().TryEnqueue([self] {
            self->pending = false;
            if (const auto text = self->row.get(); text && text.XamlRoot())
            {
                // TextPointer bounds are empty during measure/arrange. Finish
                // that layout before using them to reserve the next line.
                text.UpdateLayout();
                UpdatePackageInlineMetrics(text);
            }
        })) pending = false;
    }

    winrt::weak_ref<muxc::RichTextBlock> row;
    bool pending = false;
};

void ApplyAccentButtonStyle(const muxc::Button& button) noexcept
{
    try
    {
        if (const auto application = mux::Application::Current())
        {
            if (const auto resource = application.Resources().TryLookup(
                    winrt::box_value(L"AccentButtonStyle")))
            {
                if (const auto style = resource.try_as<mux::Style>())
                    button.Style(style);
            }
        }
    }
    catch (...)
    {
    }
}

std::wstring Lower(std::wstring value)
{
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t value) {
            return static_cast<wchar_t>(std::towlower(value));
        });
    return value;
}

bool ContainsInsensitive(
    std::wstring_view haystack,
    std::wstring_view needle)
{
    if (needle.empty())
        return true;
    return Lower(std::wstring(haystack)).find(
               Lower(std::wstring(needle))) != std::wstring::npos;
}

std::wstring JoinMetadata(
    std::initializer_list<std::wstring_view> values)
{
    std::wstring result;
    for (const std::wstring_view value : values)
    {
        if (value.empty())
            continue;
        if (!result.empty())
            result.append(L" · ");
        result.append(value);
    }
    return result;
}

muxc::InfoBarSeverity ToInfoBarSeverity(
    WidgetsPageFeedbackSeverity severity)
{
    switch (severity)
    {
    case WidgetsPageFeedbackSeverity::Success:
        return muxc::InfoBarSeverity::Success;
    case WidgetsPageFeedbackSeverity::Warning:
        return muxc::InfoBarSeverity::Warning;
    case WidgetsPageFeedbackSeverity::Error:
        return muxc::InfoBarSeverity::Error;
    case WidgetsPageFeedbackSeverity::None:
    case WidgetsPageFeedbackSeverity::Informational:
    default:
        return muxc::InfoBarSeverity::Informational;
    }
}

struct CallbackGenerationGate
{
    std::atomic<std::uint64_t> generation{0};
    std::atomic<std::uint64_t> activation{0};
    std::atomic_bool active{false};
    std::atomic_bool closed{false};
};

} // namespace

struct WidgetsPagePresenter::Impl
{
    struct PackageRowBinding
    {
        std::wstring packageId;
        muxc::Border card{nullptr};
        muxc::TextBlock name{nullptr};
        muxc::TextBlock metadata{nullptr};
        muxc::RichTextBlock descriptionRow{nullptr};
        std::shared_ptr<PackageInlineMetricsRefresh> descriptionRefresh;
        muxc::TextBlock version{nullptr};
        muxc::TextBlock author{nullptr};
        muxc::TextBlock sourceId{nullptr};
        muxc::Button enabledAction{nullptr};
        muxc::Button addAction{nullptr};
        muxc::ComboBox versionSelector{nullptr};
        std::vector<muxc::Button> advancedActions;
        std::vector<std::function<void()>> revokers;
        muxc::Expander details{nullptr};
        muxc::Expander permissions{nullptr};
        mux::FrameworkElement permissionTarget{nullptr};
    };

    explicit Impl(LocalizeCallback callback, const mux::Style& style,
        const mux::DataTemplate& fluentTemplate,
        const mux::DataTemplate& fontAwesomeTemplate)
        : localize(std::move(callback)), cardStyle(style),
          fluentGlyphTemplate(fluentTemplate),
          fontAwesomeGlyphTemplate(fontAwesomeTemplate),
          callbackGate(std::make_shared<CallbackGenerationGate>())
    {
        BuildControls();
        HookStaticEvents();
        RefreshLocalizedText();
        RenderTask();
        RenderFeedback();
    }

    LocalizeCallback localize;
    WidgetsPageActions actions;
    mux::Style cardStyle{nullptr};
    mux::DataTemplate fluentGlyphTemplate{nullptr};
    mux::DataTemplate fontAwesomeGlyphTemplate{nullptr};
    muxc::StackPanel root{nullptr};
    muxc::InfoBar feedbackBar{nullptr};
    muxc::InfoBar workshopSyncBar{nullptr};
    muxc::Button workshopCopyLogs{nullptr};
    muxc::StackPanel controlRoot{nullptr};
    muxc::TextBlock controlIntroTitle{nullptr};
    muxc::TextBlock controlIntroDescription{nullptr};
    presenter_controls::SettingRow agentAccessRow;
    muxc::ToggleSwitch agentAccessToggle{nullptr};
    std::function<void(bool)> agentAccessChanged;
    winrt::event_token agentAccessToken{};
    presenter_controls::SettingRow agentInputBorderRow;
    muxc::ToggleSwitch agentInputBorderToggle{nullptr};
    std::function<void(bool)> agentInputBorderChanged;
    winrt::event_token agentInputBorderToken{};
    SettingsCard controlSkillCard;
    presenter_controls::SettingRow controlSkillActionsRow;
    muxc::Button controlSkillApplyButton{nullptr};
    muxc::Button controlSkillRefreshButton{nullptr};
    muxc::StackPanel controlSkillRows{nullptr};
    std::vector<WidgetAgentSkillTargetSnapshot> controlAgentSkills;
    int controlAgentSkillTargetMask = 0;
    std::wstring controlAgentSkillStatusError;
    std::wstring controlAgentSkillActionStatus;
    mux::FrameworkElement firstControlSkillTarget{nullptr};
    std::vector<std::function<void()>> controlSkillRevokers;
    winrt::event_token controlSkillApplyToken{};
    winrt::event_token controlSkillRefreshToken{};
    muxc::StackPanel developerRoot{nullptr};
    muxc::InfoBar developerFeedbackBar{nullptr};
    muxc::StackPanel debugRoot{nullptr};
    muxc::InfoBar debugFeedbackBar{nullptr};

    SettingsCard filterCard;
    SettingsCard developerOverridesCard;
    SettingsCard developerWorkspaceCard;
    SettingsCard developerCliCard;
    SettingsCard developerPublishCard;
    SettingsCard developerReferenceCard;
    SettingsCard developerToolsCard;
    SettingsCard debugRuntimeCard;

    muxc::TextBox searchBox{nullptr};
    muxc::ScrollViewer filterScroll{nullptr};
    muxc::StackPanel filterActions{nullptr};
    muxc::RadioButton allFilterButton{nullptr};
    muxc::RadioButton installedFilterButton{nullptr};
    muxc::RadioButton disabledFilterButton{nullptr};
    muxc::RadioButton includedFilterButton{nullptr};
    muxc::RadioButton historicalFilterButton{nullptr};
    muxc::RadioButton developmentFilterButton{nullptr};
    muxc::Grid managementToolbar{nullptr};
    muxc::Grid managementActions{nullptr};
    muxc::Button installFileButton{nullptr};
    muxc::Button workshopButton{nullptr};
    muxc::Button selfDevelopButton{nullptr};
    muxc::Grid taskPanel{nullptr};
    muxc::StackPanel searchStatusPanel{nullptr};
    muxc::ProgressRing searchStatusRing{nullptr};
    muxc::TextBlock searchStatusText{nullptr};
    muxc::ProgressBar taskProgress{nullptr};
    muxc::TextBlock taskStatus{nullptr};
    muxc::Button cancelTaskButton{nullptr};
    muxc::StackPanel installedRows{nullptr};
    muxc::StackPanel developerOverrideRows{nullptr};
    presenter_controls::SettingRow agentSkillActionsRow;
    muxc::ComboBox agentSkillEditionSelector{nullptr};
    muxc::StackPanel agentSkillActions{nullptr};
    muxc::Button agentSkillApplyButton{nullptr};
    muxc::Button agentSkillRefreshButton{nullptr};
    muxc::StackPanel agentSkillRows{nullptr};
    presenter_controls::SettingRow developmentWorkspaceRow;
    muxc::Button openDevelopmentFolderButton{nullptr};
    muxc::TextBlock developmentWorkspacePath{nullptr};
    muxc::StackPanel cliRows{nullptr};
    presenter_controls::SettingRow publishWorkspaceRow;
    muxc::Button publishWorkspaceButton{nullptr};
    muxc::TextBlock iconReferenceTitle{nullptr};
    muxc::Expander fluentIconsExpander{nullptr};
    muxc::Expander fontAwesomeIconsExpander{nullptr};
    muxc::GridView fluentIconsGrid{nullptr};
    muxc::GridView fontAwesomeIconsGrid{nullptr};
    muxc::TextBlock fluentIconsCount{nullptr};
    muxc::TextBlock fontAwesomeIconsCount{nullptr};
    presenter_controls::SettingRow developerErrorActionsRow;
    muxc::StackPanel developerErrorActions{nullptr};
    muxc::Button copyAllErrorsButton{nullptr};
    muxc::Button clearAllErrorsButton{nullptr};
    muxc::ScrollViewer developerErrorScroller{nullptr};
    muxc::StackPanel developerErrorRows{nullptr};
    presenter_controls::SettingRow developerDiagnosticActionsRow;
    muxc::Button copyDiagnosticsButton{nullptr};
    muxc::Button developerRefreshButton{nullptr};
    muxc::StackPanel developerDiagnosticRows{nullptr};
    muxc::Button debugRefreshButton{nullptr};
    muxc::StackPanel debugDiagnosticRows{nullptr};

    mux::FrameworkElement firstPackageTarget{nullptr};
    mux::FrameworkElement firstIncludedPackageTarget{nullptr};
    mux::FrameworkElement firstPermissionTarget{nullptr};
    mux::FrameworkElement firstDeveloperOverrideTarget{nullptr};
    mux::FrameworkElement firstDeveloperDiagnosticTarget{nullptr};
    mux::FrameworkElement firstDebugDiagnosticTarget{nullptr};

    std::vector<InstalledWidgetPackageSnapshot> packages;
    std::vector<PackageRowBinding> packageRowBindings;
    std::vector<WidgetAgentSkillTargetSnapshot> agentSkills;
    std::vector<WidgetRuntimeErrorSnapshot> errors;
    std::vector<WidgetRuntimeDiagnosticSnapshot> diagnostics;
    std::vector<WidgetSourceGroupSnapshot> sources;
    WidgetsPageTaskSnapshot task;
    WidgetsPageFeedbackSnapshot feedback;
    WidgetsPageFeedbackSnapshot renderedFeedback;
    WidgetsPageFeedbackSeverity workshopSyncSeverity = WidgetsPageFeedbackSeverity::None;
    std::wstring workshopSyncAffectedItems;
    std::wstring workshopSyncLog;
    bool workshopSyncCacheIssue = false;
    bool workshopSyncPackageIssue = false;
    std::wstring query;
    std::wstring permissionPackage;
    std::wstring developmentWorkspace;
    std::wstring componentCliPath;
    std::wstring developerActionStatus;
    std::wstring agentSkillStatusError;
    int agentSkillTargetMask = 0;
    bool agentSkillBasicEdition = false;
    bool workshopAvailable = false;
    bool developerPublisherAvailable = false;
    bool developerOverridesVisible = false;
    PackageFilter filter = PackageFilter::All;

    std::uint64_t generation = 0;
    std::uint64_t revision = 0;
    std::uint64_t searchRevision = 0;
    std::uint64_t requestedSearchRevision = 0;
    bool hasRevision = false;
    bool updatingControls = false;
    bool composingSearch = false;
    bool active = false;
    bool closed = false;

    std::shared_ptr<CallbackGenerationGate> callbackGate;
    std::vector<std::function<void()>> developerRevokers;
    std::vector<std::function<void()>> debugRevokers;

    winrt::event_token searchChangedToken{};
    winrt::event_token workshopCopyLogsToken{};
    winrt::event_token searchCompositionStartedToken{};
    winrt::event_token searchCompositionEndedToken{};
    winrt::event_token allFilterToken{};
    winrt::event_token installedFilterToken{};
    winrt::event_token disabledFilterToken{};
    winrt::event_token includedFilterToken{};
    winrt::event_token historicalFilterToken{};
    winrt::event_token developmentFilterToken{};
    winrt::event_token installFileToken{};
    winrt::event_token managementToolbarSizeToken{};
    winrt::event_token workshopToken{};
    winrt::event_token selfDevelopToken{};
    winrt::event_token cancelTaskToken{};
    winrt::event_token developerRefreshToken{};
    winrt::event_token agentSkillApplyToken{};
    winrt::event_token agentSkillRefreshToken{};
    winrt::event_token agentSkillEditionToken{};
    winrt::event_token openDevelopmentFolderToken{};
    winrt::event_token publishWorkspaceToken{};
    winrt::event_token copyAllErrorsToken{};
    winrt::event_token clearAllErrorsToken{};
    winrt::event_token copyDiagnosticsToken{};
    winrt::event_token fluentIconClickToken{};
    winrt::event_token fontAwesomeIconClickToken{};
    winrt::event_token fluentIconContainerToken{};
    winrt::event_token fontAwesomeIconContainerToken{};
    winrt::event_token debugRefreshToken{};

    [[nodiscard]] std::wstring L(
        std::string_view key,
        std::wstring_view fallback = {}) const
    {
        if (localize)
        {
            std::wstring value = localize(key);
            if (!value.empty())
                return value;
        }
        return std::wstring(fallback);
    }

    [[nodiscard]] std::wstring PermissionStateText(
        WidgetPackagePermissionState state) const
    {
        switch (state)
        {
        case WidgetPackagePermissionState::LegacyImplicit:
            return L("app.settings.widgets_permission_state_legacy",
                L"Not reviewed");
        case WidgetPackagePermissionState::Pending:
            return L("app.settings.widgets_permission_state_pending",
                L"Waiting for approval");
        case WidgetPackagePermissionState::Granted:
            return L("app.settings.widgets_permission_state_granted",
                L"Allowed");
        case WidgetPackagePermissionState::Denied:
            return L("app.settings.widgets_permission_state_denied",
                L"Not allowed");
        case WidgetPackagePermissionState::MissingRequired:
        default:
            return L("app.settings.widgets_permission_state_missing_required",
                L"Required access missing");
        }
    }

    [[nodiscard]] std::wstring TaskText(WidgetsPageTaskKind kind) const
    {
        switch (kind)
        {
        case WidgetsPageTaskKind::Searching:
            return L("app.settings.widgets_search", L"Searching");
        case WidgetsPageTaskKind::Installing:
            return L("app.settings.widgets_install", L"Installing");
        case WidgetsPageTaskKind::Uninstalling:
            return L("app.settings.widgets_uninstall", L"Uninstalling");
        case WidgetsPageTaskKind::SynchronizingWorkshop:
            return L("app.settings.widgets_source_steam",
                L"Synchronizing Workshop");
        case WidgetsPageTaskKind::ApplyingPermissions:
            return L("app.settings.widgets_manage_permissions",
                L"Applying permissions");
        case WidgetsPageTaskKind::ApplyingDevelopmentOverride:
            return L("app.settings.widgets_development",
                L"Applying development override");
        case WidgetsPageTaskKind::AddingToDesktop:
            return L("app.widget_preview.add_to_desktop",
                L"Adding to desktop");
        case WidgetsPageTaskKind::ExportingPackage:
            return L("app.settings.widgets_exporting_package", L"Exporting package");
        case WidgetsPageTaskKind::None:
        default:
            return {};
        }
    }

    [[nodiscard]] std::wstring PackageStateText(
        const InstalledWidgetPackageSnapshot& package,
        bool showsVersionSelector) const
    {
        if (!package.valid)
        {
            return !package.workshopInstallFailures.empty()
                ? L("app.settings.widgets_workshop_install_failed",
                    L"Workshop install failed")
                : L("app.settings.invalid", L"Invalid");
        }
        if (package.historicalBuiltin)
        {
            std::wstring status;
            if (!package.enabled) status = L("app.settings.widgets_disabled", L"Disabled");
            if (package.maintenanceEnded)
            {
                if (!status.empty()) status += L" · ";
                status += L("app.settings.widgets_unmaintained", L"No longer maintained");
            }
            return status;
        }
        if (showsVersionSelector || package.development || package.canEnable)
            return {};
        return L("app.settings.valid", L"Valid");
    }

    static std::wstring CodepointText(std::uint32_t codepoint)
    {
        if (codepoint <= 0xFFFF)
            return std::wstring(1, static_cast<wchar_t>(codepoint));
        codepoint -= 0x10000;
        return {static_cast<wchar_t>(0xD800 + (codepoint >> 10)),
            static_cast<wchar_t>(0xDC00 + (codepoint & 0x3FF))};
    }

    static bool CopyText(std::wstring_view text) noexcept
    {
        try
        {
            wad::DataPackage package;
            package.SetText(winrt::hstring(text));
            wad::Clipboard::SetContent(package);
            wad::Clipboard::Flush();
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    static std::uint32_t CodepointFromText(std::wstring_view text) noexcept
    {
        if (text.empty()) return 0;
        const std::uint32_t first = text.front();
        if (first >= 0xD800 && first <= 0xDBFF && text.size() > 1)
        {
            const std::uint32_t second = text[1];
            if (second >= 0xDC00 && second <= 0xDFFF)
            {
                return 0x10000 + ((first - 0xD800) << 10) +
                    (second - 0xDC00);
            }
        }
        return first;
    }

    [[nodiscard]] std::wstring GlyphTooltip(
        std::string_view key,
        std::wstring_view fallback,
        std::wstring_view glyph) const
    {
        wchar_t codepoint[16]{};
        swprintf_s(codepoint, L"%04X", CodepointFromText(glyph));
        std::wstring text = L(key, fallback);
        const std::size_t marker = text.find(L"%04X");
        if (marker != std::wstring::npos)
            text.replace(marker, 4, codepoint);
        return text;
    }

    winrt::Windows::Foundation::Collections::
        IObservableVector<winrt::Windows::Foundation::IInspectable>
    IconGlyphItems(icon_fonts::BundledFont font) const
    {
        auto values = winrt::single_threaded_observable_vector<
            winrt::Windows::Foundation::IInspectable>();
        for (const auto codepoint : icon_fonts::BundledPrivateUseCodepoints(
                 GetExecutableDirectoryPath(), font))
        {
            values.Append(winrt::box_value(CodepointText(codepoint)));
        }
        return values;
    }

    void InitializeIconReference(
        muxc::Expander& expander,
        muxc::TextBlock& count,
        muxc::GridView& grid,
        std::string_view titleKey,
        std::wstring_view titleFallback,
        std::string_view hintKey,
        std::wstring_view hintFallback,
        const mux::DataTemplate& itemTemplate,
        const winrt::Windows::Foundation::Collections::
            IObservableVector<winrt::Windows::Foundation::IInspectable>&
                items)
    {
        expander = muxc::Expander{};
        presenter_controls::StyleInlineSettingsExpander(expander);
        expander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        expander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        muxc::StackPanel header;
        header.Spacing(3.0);
        muxc::TextBlock title;
        title.Text(L(titleKey, titleFallback));
        title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        title.TextWrapping(mux::TextWrapping::Wrap);
        header.Children().Append(title);
        header.Children().Append(MakeSecondaryText(
            L(hintKey, hintFallback)));
        expander.Header(header);

        muxc::StackPanel body;
        body.Spacing(8.0);
        count = muxc::TextBlock{};
        count.Opacity(0.72);
        body.Children().Append(count);
        grid = muxc::GridView{};
        grid.Height(220.0);
        grid.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        grid.SelectionMode(muxc::ListViewSelectionMode::None);
        grid.IsItemClickEnabled(true);
        grid.ItemsSource(items);
        grid.ItemTemplate(itemTemplate);
        body.Children().Append(grid);
        expander.Content(body);
        StretchExpanderBody(expander, body);
    }

    void BuildControls()
    {
        root = muxc::StackPanel{};
        root.Spacing(24.0);
        root.HorizontalAlignment(mux::HorizontalAlignment::Stretch);

        feedbackBar = muxc::InfoBar{};
        feedbackBar.IsClosable(true);
        feedbackBar.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(feedbackBar);
        root.Children().Append(feedbackBar);
        workshopSyncBar = muxc::InfoBar{};
        workshopSyncBar.IsClosable(false);
        workshopSyncBar.IsOpen(false);
        workshopCopyLogs = muxc::Button{};
        workshopCopyLogs.HorizontalAlignment(mux::HorizontalAlignment::Right);
        workshopSyncBar.ActionButton(workshopCopyLogs);
        presenter_controls::BindInfoBarVisibility(workshopSyncBar);
        root.Children().Append(workshopSyncBar);

        managementActions = muxc::Grid{};
        managementActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        managementActions.VerticalAlignment(mux::VerticalAlignment::Center);
        managementActions.ColumnSpacing(8.0);

        installFileButton = muxc::Button{};
        workshopButton = muxc::Button{};
        selfDevelopButton = muxc::Button{};
        int commandColumn = 0;
        for (const muxc::Control& button : {
                 installFileButton.as<muxc::Control>(),
                 workshopButton.as<muxc::Control>(),
                 selfDevelopButton.as<muxc::Control>()})
        {
            button.UseSystemFocusVisuals(true);
            button.MinHeight(32.0);
            button.MinWidth(96.0);
            button.MaxWidth(160.0);
            button.Padding({12, 4, 12, 4});
            button.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            button.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
            button.VerticalContentAlignment(mux::VerticalAlignment::Center);
            muxc::ColumnDefinition column;
            column.Width(mux::GridLengthHelper::Auto());
            managementActions.ColumnDefinitions().Append(column);
            muxc::Grid::SetColumn(button, commandColumn++);
            managementActions.Children().Append(button);
        }

        muxc::StackPanel installedSection;
        installedSection.Spacing(8);
        root.Children().Append(installedSection);
        InitializeCard(filterCard, cardStyle, installedSection);
        filterCard.heading.Orientation(muxc::Orientation::Horizontal);
        filterCard.heading.Spacing(12.0);
        filterCard.title.VerticalAlignment(mux::VerticalAlignment::Center);
        searchStatusPanel = muxc::StackPanel{};
        searchStatusPanel.Orientation(muxc::Orientation::Horizontal);
        searchStatusPanel.Spacing(6.0);
        searchStatusPanel.VerticalAlignment(mux::VerticalAlignment::Center);
        searchStatusPanel.Visibility(mux::Visibility::Collapsed);
        searchStatusRing = muxc::ProgressRing{};
        searchStatusRing.Width(14.0); searchStatusRing.Height(14.0);
        searchStatusRing.MinWidth(0.0); searchStatusRing.MinHeight(0.0);
        searchStatusRing.IsActive(false);
        searchStatusText = muxc::TextBlock{};
        searchStatusText.FontSize(12.0);
        searchStatusText.Opacity(0.68);
        searchStatusText.VerticalAlignment(mux::VerticalAlignment::Center);
        muxa::AutomationProperties::SetLiveSetting(searchStatusText,
            muxa::Peers::AutomationLiveSetting::Polite);
        searchStatusPanel.Children().Append(searchStatusRing);
        searchStatusPanel.Children().Append(searchStatusText);
        filterCard.heading.Children().Append(searchStatusPanel);

        searchBox = muxc::TextBox{};
        searchBox.HorizontalAlignment(mux::HorizontalAlignment::Left);
        searchBox.Width(240.0);
        searchBox.MinWidth(200.0);
        searchBox.VerticalAlignment(mux::VerticalAlignment::Center);
        searchBox.UseSystemFocusVisuals(true);
        managementToolbar = muxc::Grid{};
        managementToolbar.ColumnSpacing(8.0);
        muxc::ColumnDefinition searchColumn, commandsColumn;
        searchColumn.Width({1, mux::GridUnitType::Star});
        commandsColumn.Width({1, mux::GridUnitType::Auto});
        managementToolbar.ColumnDefinitions().Append(searchColumn);
        managementToolbar.ColumnDefinitions().Append(commandsColumn);
        for (int row = 0; row < 2; ++row)
        {
            muxc::RowDefinition definition;
            definition.Height(mux::GridLengthHelper::Auto());
            managementToolbar.RowDefinitions().Append(definition);
        }
        managementToolbar.Children().Append(searchBox);
        muxc::Grid::SetColumn(managementActions, 1);
        managementToolbar.Children().Append(managementActions);
        managementToolbarSizeToken = managementToolbar.SizeChanged(
            [this](const auto&, const mux::SizeChangedEventArgs&) {
                UpdateManagementToolbarLayout();
            });
        filterCard.content.Children().Append(managementToolbar);

        filterActions = muxc::StackPanel{};
        filterActions.Orientation(muxc::Orientation::Horizontal);
        filterActions.Spacing(8.0);
        filterActions.HorizontalAlignment(mux::HorizontalAlignment::Left);
        allFilterButton = muxc::RadioButton{};
        installedFilterButton = muxc::RadioButton{};
        disabledFilterButton = muxc::RadioButton{};
        includedFilterButton = muxc::RadioButton{};
        historicalFilterButton = muxc::RadioButton{};
        developmentFilterButton = muxc::RadioButton{};
        for (const muxc::RadioButton& button : {allFilterButton,
                 installedFilterButton, disabledFilterButton, includedFilterButton,
                 historicalFilterButton, developmentFilterButton})
        {
            button.UseSystemFocusVisuals(true);
            button.GroupName(L"WidgetsPackageFilter");
            button.MinWidth(0);
            button.HorizontalAlignment(mux::HorizontalAlignment::Left);
            filterActions.Children().Append(button);
        }
        filterScroll = muxc::ScrollViewer{};
        filterScroll.HorizontalScrollMode(muxc::ScrollMode::Enabled);
        filterScroll.HorizontalScrollBarVisibility(muxc::ScrollBarVisibility::Auto);
        filterScroll.VerticalScrollMode(muxc::ScrollMode::Disabled);
        filterScroll.VerticalScrollBarVisibility(muxc::ScrollBarVisibility::Disabled);
        filterScroll.Content(filterActions);
        filterCard.content.Children().Append(filterScroll);

        taskProgress = muxc::ProgressBar{};
        taskStatus = muxc::TextBlock{};
        cancelTaskButton = muxc::Button{};
        cancelTaskButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        cancelTaskButton.UseSystemFocusVisuals(true);
        taskPanel = presenter_controls::BuildOperationProgressRow(taskStatus, cancelTaskButton, taskProgress);
        presenter_controls::StyleSettingsSubrow(taskPanel, false, 0.0);
        taskPanel.Padding({0.0, 8.0, 0.0, 8.0}); // The enclosing card already provides the horizontal inset.
        taskPanel.Visibility(mux::Visibility::Collapsed);
        filterCard.content.Children().Append(taskPanel);

        installedRows = muxc::StackPanel{};
        installedRows.Spacing(8.0);
        installedRows.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        installedSection.Children().Append(installedRows);

        controlRoot = muxc::StackPanel{};
        controlRoot.Spacing(24.0);
        controlRoot.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        muxc::Border controlIntroCard;
        muxc::StackPanel controlIntroContent;
        controlIntroTitle = muxc::TextBlock{};
        presenter_controls::StyleSettingsSectionHeading(controlIntroTitle);
        controlIntroDescription = MakeSecondaryText(L"");
        muxc::StackPanel description;
        description.Spacing(4.0);
        description.Children().Append(controlIntroTitle);
        description.Children().Append(controlIntroDescription);
        muxc::Border descriptionRow;
        descriptionRow.Child(description);
        controlIntroContent.Children().Append(descriptionRow);
        agentAccessToggle = muxc::ToggleSwitch{};
        agentAccessRow.Initialize(agentAccessToggle);
        controlIntroContent.Children().Append(agentAccessRow.root);
        agentInputBorderToggle = muxc::ToggleSwitch{};
        agentInputBorderRow.Initialize(agentInputBorderToggle);
        controlIntroContent.Children().Append(agentInputBorderRow.root);
        presenter_controls::UpdateSettingsSubrows(controlIntroContent, 0.0);
        presenter_controls::InitializeSettingsGroup(
            controlIntroCard, nullptr, controlIntroContent, cardStyle);
        controlRoot.Children().Append(controlIntroCard);

        InitializeCard(controlSkillCard, cardStyle, controlRoot);
        controlSkillApplyButton = muxc::Button{};
        controlSkillApplyButton.UseSystemFocusVisuals(true);
        ApplyAccentButtonStyle(controlSkillApplyButton);
        controlSkillRefreshButton = muxc::Button{};
        controlSkillRefreshButton.UseSystemFocusVisuals(true);
        muxc::StackPanel controlActions;
        controlActions.Orientation(muxc::Orientation::Horizontal);
        controlActions.Spacing(8.0);
        controlActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        controlActions.Children().Append(controlSkillApplyButton);
        controlActions.Children().Append(controlSkillRefreshButton);
        controlSkillActionsRow.Initialize(controlActions, 0.0);
        controlSkillActionsRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        controlSkillCard.content.Children().Append(controlSkillActionsRow.root);
        controlSkillRows = muxc::StackPanel{};
        controlSkillRows.Spacing(8.0);
        controlSkillRows.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        controlSkillCard.content.Children().Append(controlSkillRows);

        developerRoot = muxc::StackPanel{};
        developerRoot.Spacing(24.0);
        developerRoot.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        developerFeedbackBar = muxc::InfoBar{};
        developerFeedbackBar.IsClosable(true);
        developerFeedbackBar.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(developerFeedbackBar);
        developerRoot.Children().Append(developerFeedbackBar);
        InitializeCard(developerOverridesCard, cardStyle, developerRoot);
        developerOverridesCard.root.IsTabStop(true);
        developerOverridesCard.root.UseSystemFocusVisuals(true);
        agentSkillActions = muxc::StackPanel{};
        agentSkillActions.Orientation(muxc::Orientation::Horizontal);
        agentSkillActions.Spacing(8.0);
        agentSkillActions.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        agentSkillEditionSelector = muxc::ComboBox{};
        agentSkillEditionSelector.UseSystemFocusVisuals(true);
        agentSkillEditionSelector.VerticalAlignment(mux::VerticalAlignment::Center);
        agentSkillApplyButton = muxc::Button{};
        agentSkillApplyButton.UseSystemFocusVisuals(true);
        ApplyAccentButtonStyle(agentSkillApplyButton);
        agentSkillRefreshButton = muxc::Button{};
        agentSkillRefreshButton.UseSystemFocusVisuals(true);
        agentSkillActions.Children().Append(agentSkillEditionSelector);
        agentSkillActions.Children().Append(agentSkillApplyButton);
        agentSkillActions.Children().Append(agentSkillRefreshButton);
        agentSkillActionsRow.Initialize(agentSkillActions, 0.0);
        agentSkillActionsRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        developerOverridesCard.content.Children().Append(
            agentSkillActionsRow.root);
        agentSkillRows = muxc::StackPanel{};
        agentSkillRows.Spacing(8.0);
        agentSkillRows.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        developerOverridesCard.content.Children().Append(agentSkillRows);
        developerOverrideRows = muxc::StackPanel{};
        developerOverrideRows.Spacing(8.0);
        developerOverrideRows.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        // Retained as an implementation cache for package rows used on the
        // main Widgets page; DrawWidgetDeveloperTools did not surface them.

        InitializeCard(developerWorkspaceCard, cardStyle, developerRoot);
        openDevelopmentFolderButton = muxc::Button{};
        openDevelopmentFolderButton.UseSystemFocusVisuals(true);
        openDevelopmentFolderButton.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        developmentWorkspaceRow.Initialize(openDevelopmentFolderButton);
        developmentWorkspaceRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        developerWorkspaceCard.content.Children().Append(
            developmentWorkspaceRow.root);
        developmentWorkspacePath = MakeSecondaryText(L"");
        developmentWorkspacePath.IsTextSelectionEnabled(true);
        developerWorkspaceCard.content.Children().Append(
            developmentWorkspacePath);

        muxc::StackPanel cliPublishCards;
        cliPublishCards.Spacing(8.0);
        developerRoot.Children().Append(cliPublishCards);
        InitializeCard(developerCliCard, cardStyle, cliPublishCards);
        cliRows = muxc::StackPanel{};
        cliRows.Spacing(8.0);
        cliRows.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        developerCliCard.content.Children().Append(cliRows);

        InitializeCard(developerPublishCard, cardStyle, cliPublishCards);
        publishWorkspaceButton = muxc::Button{};
        publishWorkspaceButton.UseSystemFocusVisuals(true);
        publishWorkspaceButton.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        publishWorkspaceButton.VerticalAlignment(mux::VerticalAlignment::Center);
        publishWorkspaceButton.VerticalContentAlignment(mux::VerticalAlignment::Center);
        publishWorkspaceRow.Initialize(publishWorkspaceButton);
        publishWorkspaceRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        developerPublishCard.heading.Children().Clear();
        developerPublishCard.heading.Visibility(mux::Visibility::Collapsed);
        developerPublishCard.title = publishWorkspaceRow.label;
        developerPublishCard.content.Children().Append(publishWorkspaceRow.root);

        InitializeCard(developerReferenceCard, cardStyle, developerRoot);
        iconReferenceTitle = muxc::TextBlock{};
        iconReferenceTitle.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        iconReferenceTitle.TextWrapping(mux::TextWrapping::Wrap);
        developerReferenceCard.content.Children().Append(
            iconReferenceTitle);
        InitializeIconReference(fluentIconsExpander, fluentIconsCount,
            fluentIconsGrid, "app.settings.fluent_icons",
            L"Fluent System Icons Regular Characters",
            "app.settings.fluent_icon_hint",
            L"Click an icon to copy it. Set iconFont = \"fluent\" on the "
                L"Lua menu item that uses it.",
            fluentGlyphTemplate,
            IconGlyphItems(icon_fonts::BundledFont::FluentRegular));
        developerReferenceCard.content.Children().Append(
            fluentIconsExpander);
        InitializeIconReference(fontAwesomeIconsExpander,
            fontAwesomeIconsCount, fontAwesomeIconsGrid,
            "app.settings.fa_icons", L"Font Awesome Icon Characters",
            "app.settings.fa_icon_hint",
            L"Click an icon to copy its character, then paste it into a Lua "
                L"menu item's icon field.",
            fontAwesomeGlyphTemplate,
            IconGlyphItems(icon_fonts::BundledFont::FontAwesomeSolid));
        developerReferenceCard.content.Children().Append(
            fontAwesomeIconsExpander);

        InitializeCard(developerToolsCard, cardStyle, developerRoot);
        developerToolsCard.root.IsTabStop(true);
        developerToolsCard.root.UseSystemFocusVisuals(true);
        developerErrorActions = muxc::StackPanel{};
        developerErrorActions.Orientation(muxc::Orientation::Horizontal);
        developerErrorActions.Spacing(8.0);
        developerErrorActions.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        copyAllErrorsButton = muxc::Button{};
        copyAllErrorsButton.UseSystemFocusVisuals(true);
        clearAllErrorsButton = muxc::Button{};
        clearAllErrorsButton.UseSystemFocusVisuals(true);
        developerErrorActions.Children().Append(copyAllErrorsButton);
        developerErrorActions.Children().Append(clearAllErrorsButton);
        developerErrorActionsRow.Initialize(developerErrorActions);
        developerErrorActionsRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        developerToolsCard.content.Children().Append(
            developerErrorActionsRow.root);
        developerErrorRows = muxc::StackPanel{};
        developerErrorRows.Spacing(8.0);
        developerErrorRows.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        developerErrorScroller = muxc::ScrollViewer{};
        developerErrorScroller.MaxHeight(160.0);
        developerErrorScroller.HorizontalScrollBarVisibility(
            muxc::ScrollBarVisibility::Auto);
        developerErrorScroller.VerticalScrollBarVisibility(
            muxc::ScrollBarVisibility::Auto);
        developerErrorScroller.Content(developerErrorRows);
        developerToolsCard.content.Children().Append(
            developerErrorScroller);
        copyDiagnosticsButton = muxc::Button{};
        copyDiagnosticsButton.UseSystemFocusVisuals(true);
        copyDiagnosticsButton.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        developerDiagnosticActionsRow.Initialize(copyDiagnosticsButton);
        developerDiagnosticActionsRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        developerToolsCard.content.Children().Append(
            developerDiagnosticActionsRow.root);
        developerRefreshButton = muxc::Button{};
        developerRefreshButton.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        developerRefreshButton.UseSystemFocusVisuals(true);
        developerDiagnosticRows = muxc::StackPanel{};
        developerDiagnosticRows.Spacing(8.0);
        developerDiagnosticRows.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        developerToolsCard.content.Children().Append(
            developerDiagnosticRows);

        debugRoot = muxc::StackPanel{};
        debugRoot.Spacing(24.0);
        debugRoot.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        debugFeedbackBar = muxc::InfoBar{};
        debugFeedbackBar.IsClosable(true);
        debugFeedbackBar.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(debugFeedbackBar);
        debugRoot.Children().Append(debugFeedbackBar);
        InitializeCard(debugRuntimeCard, cardStyle, debugRoot);
        debugRuntimeCard.root.IsTabStop(true);
        debugRuntimeCard.root.UseSystemFocusVisuals(true);
        debugRefreshButton = muxc::Button{};
        debugRefreshButton.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        debugRefreshButton.UseSystemFocusVisuals(true);
        debugRuntimeCard.content.Children().Append(debugRefreshButton);
        debugDiagnosticRows = muxc::StackPanel{};
        debugDiagnosticRows.Spacing(8.0);
        debugDiagnosticRows.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        debugRuntimeCard.content.Children().Append(debugDiagnosticRows);
    }

    void SearchFromInput()
    {
        if (updatingControls || closed || !active || composingSearch)
            return;
        const auto text = searchBox.Text();
        if (query == text.c_str())
            return;

        permissionPackage.clear();
        query = text.c_str();
        RenderInstalledRows();
        WidgetsPageRequest request;
        request.command = WidgetsPageCommand::SearchSources;
        request.query = query;
        request.searchRevision = ++requestedSearchRevision;
        Emit(std::move(request));
    }

    void HookStaticEvents()
    {
        workshopCopyLogsToken = workshopCopyLogs.Click([this](const auto&, const auto&) {
            if (closed || !active || workshopSyncLog.empty()) return;
            const auto label = CopyText(workshopSyncLog)
                ? L("app.settings.widgets_cli_copied", L"Copied.")
                : L("quickNav.copyFailed", L"Copy failed; try again");
            workshopCopyLogs.Content(winrt::box_value(label));
            SetAutomation(workshopCopyLogs, label);
        });
        agentAccessToken = agentAccessToggle.Toggled(
            [this](const auto&, const auto&) {
                if (!updatingControls && !closed && active && agentAccessChanged)
                    agentAccessChanged(agentAccessToggle.IsOn());
            });
        agentInputBorderToken = agentInputBorderToggle.Toggled(
            [this](const auto&, const auto&) {
                if (!updatingControls && !closed && active && agentInputBorderChanged)
                    agentInputBorderChanged(agentInputBorderToggle.IsOn());
            });
        searchChangedToken = searchBox.TextChanged(
            [this](const auto&, const auto&) { SearchFromInput(); });
        searchCompositionStartedToken = searchBox.TextCompositionStarted(
            [this](const auto&, const auto&) { composingSearch = true; });
        searchCompositionEndedToken = searchBox.TextCompositionEnded(
            [this](const auto&, const auto&) {
                composingSearch = false;
                SearchFromInput();
            });

        const auto selectFilter = [this](PackageFilter selected) {
            if (updatingControls || closed || !active)
                return;
            filter = selected;
            permissionPackage.clear();
            RefreshFilterItems();
            RenderInstalledRows();
        };
        allFilterToken = allFilterButton.Checked(
            [selectFilter](
                const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                selectFilter(PackageFilter::All);
            });
        installedFilterToken = installedFilterButton.Checked(
            [selectFilter](
                const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                selectFilter(PackageFilter::Installed);
            });
        disabledFilterToken = disabledFilterButton.Checked(
            [selectFilter](const auto&, const auto&) {
                selectFilter(PackageFilter::Disabled);
            });
        includedFilterToken = includedFilterButton.Checked(
            [selectFilter](
                const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                selectFilter(PackageFilter::Included);
            });
        historicalFilterToken = historicalFilterButton.Checked(
            [selectFilter](const auto&, const auto&) {
                selectFilter(PackageFilter::Historical);
            });
        developmentFilterToken = developmentFilterButton.Checked(
            [selectFilter](
                const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                selectFilter(PackageFilter::Development);
            });

        installFileToken = installFileButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::BrowseInstallPackage;
                Emit(std::move(request));
            });

        workshopToken = workshopButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::OpenWorkshop;
                Emit(std::move(request));
            });

        selfDevelopToken = selfDevelopButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                if (!closed && active && actions.navigate)
                    actions.navigate(generation, SettingsRoute::ForPage(SettingsPage::DeveloperTools));
            });

        cancelTaskToken = cancelTaskButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::CancelTask;
                request.taskId = task.taskId;
                Emit(std::move(request));
            });

        developerRefreshToken = developerRefreshButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::Refresh;
                Emit(std::move(request));
            });

        agentSkillEditionToken = agentSkillEditionSelector.SelectionChanged(
            [this](const auto&, const auto&) {
                const int selected = agentSkillEditionSelector.SelectedIndex();
                const bool basic = selected == 1;
                if (updatingControls || closed || !active || selected < 0 ||
                    basic == agentSkillBasicEdition)
                    return;
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::SetAgentSkillEdition;
                request.enabled = basic;
                Emit(std::move(request));
            });
        agentSkillApplyToken = agentSkillApplyButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command =
                    WidgetsPageCommand::ApplyAgentSkillSelection;
                Emit(std::move(request));
            });
        agentSkillRefreshToken = agentSkillRefreshButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::RefreshAgentSkills;
                Emit(std::move(request));
            });
        controlSkillApplyToken = controlSkillApplyButton.Click(
            [this](const auto&, const auto&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::ApplyControlAgentSkillSelection;
                Emit(std::move(request));
            });
        controlSkillRefreshToken = controlSkillRefreshButton.Click(
            [this](const auto&, const auto&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::RefreshControlAgentSkills;
                Emit(std::move(request));
            });
        openDevelopmentFolderToken = openDevelopmentFolderButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command =
                    WidgetsPageCommand::OpenDevelopmentFolder;
                Emit(std::move(request));
            });
        publishWorkspaceToken = publishWorkspaceButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command =
                    WidgetsPageCommand::PublishDevelopmentWorkspace;
                Emit(std::move(request));
            });
        copyAllErrorsToken = copyAllErrorsButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                (void)CopyText(BuildErrorCopyText());
            });
        clearAllErrorsToken = clearAllErrorsButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::ClearWidgetErrors;
                Emit(std::move(request));
            });
        copyDiagnosticsToken = copyDiagnosticsButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                (void)CopyText(BuildDiagnosticsCopyText());
            });
        fluentIconClickToken = fluentIconsGrid.ItemClick(
            [](const winrt::Windows::Foundation::IInspectable&,
                const muxc::ItemClickEventArgs& args) {
                try
                {
                    (void)CopyText(winrt::unbox_value<winrt::hstring>(
                        args.ClickedItem()).c_str());
                }
                catch (...)
                {
                }
            });
        fontAwesomeIconClickToken = fontAwesomeIconsGrid.ItemClick(
            [](const winrt::Windows::Foundation::IInspectable&,
                const muxc::ItemClickEventArgs& args) {
                try
                {
                    (void)CopyText(winrt::unbox_value<winrt::hstring>(
                        args.ClickedItem()).c_str());
                }
                catch (...)
                {
                }
            });
        fluentIconContainerToken = fluentIconsGrid.ContainerContentChanging(
            [this](const muxc::ListViewBase&,
                const muxc::ContainerContentChangingEventArgs& args) {
                if (args.InRecycleQueue() || !args.ItemContainer()) return;
                try
                {
                    const winrt::hstring glyph =
                        winrt::unbox_value<winrt::hstring>(args.Item());
                    const std::wstring tooltip = GlyphTooltip(
                        "app.settings.fluent_copy_tooltip",
                        L"U+%04X\nClick to copy", glyph.c_str());
                    muxc::ToolTipService::SetToolTip(
                        args.ItemContainer(), winrt::box_value(tooltip));
                    SetAutomation(args.ItemContainer(), glyph.c_str(),
                        tooltip);
                }
                catch (...)
                {
                }
            });
        fontAwesomeIconContainerToken =
            fontAwesomeIconsGrid.ContainerContentChanging(
                [this](const muxc::ListViewBase&,
                    const muxc::ContainerContentChangingEventArgs& args) {
                    if (args.InRecycleQueue() || !args.ItemContainer())
                        return;
                    try
                    {
                        const winrt::hstring glyph =
                            winrt::unbox_value<winrt::hstring>(args.Item());
                        const std::wstring tooltip = GlyphTooltip(
                            "app.settings.fa_copy_tooltip",
                            L"U+%04X\nClick to copy", glyph.c_str());
                        muxc::ToolTipService::SetToolTip(
                            args.ItemContainer(), winrt::box_value(tooltip));
                        SetAutomation(args.ItemContainer(), glyph.c_str(),
                            tooltip);
                    }
                    catch (...)
                    {
                    }
                });

        debugRefreshToken = debugRefreshButton.Click(
            [this](const winrt::Windows::Foundation::IInspectable&,
                const mux::RoutedEventArgs&) {
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::Refresh;
                Emit(std::move(request));
            });
    }

    void Emit(WidgetsPageRequest request) const
    {
        if (!closed && active && actions.invoke)
            actions.invoke(generation, std::move(request));
    }

    template <typename Control, typename Handler>
    void HookClick(
        const Control& control,
        Handler&& handler,
        std::vector<std::function<void()>>& revokers)
    {
        const winrt::event_token token = control.Click(
            std::forward<Handler>(handler));
        revokers.emplace_back([control, token]() {
            control.Click(token);
        });
    }

    template <typename Handler>
    void HookToggled(
        const muxc::ToggleSwitch& control,
        Handler&& handler,
        std::vector<std::function<void()>>& revokers)
    {
        const winrt::event_token token = control.Toggled(
            std::forward<Handler>(handler));
        revokers.emplace_back([control, token]() {
            control.Toggled(token);
        });
    }

    static void Revoke(std::vector<std::function<void()>>& revokers) noexcept
    {
        for (auto& revoke : revokers)
        {
            try
            {
                revoke();
            }
            catch (...)
            {
            }
        }
        revokers.clear();
    }

    void RevokePackageRowEvents() noexcept
    {
        for (PackageRowBinding& binding : packageRowBindings)
            Revoke(binding.revokers);
    }

    [[nodiscard]] bool MatchesQuery(
        const InstalledWidgetPackageSnapshot& package) const
    {
        if (ContainsInsensitive(package.name, query) ||
            ContainsInsensitive(package.description, query) ||
            ContainsInsensitive(package.packageId, query) ||
            ContainsInsensitive(package.author, query) ||
            ContainsInsensitive(package.sourceName, query) ||
            ContainsInsensitive(package.version, query))
            return true;
        for (const auto& source : package.invalidSources)
        {
            if (ContainsInsensitive(source.sourceName, query) ||
                ContainsInsensitive(source.version, query) ||
                ContainsInsensitive(source.rootName, query))
                return true;
            for (const auto& issue : source.issues)
            {
                if (ContainsInsensitive(issue.code, query) ||
                    ContainsInsensitive(issue.message, query))
                    return true;
            }
        }
        return std::any_of(package.workshopInstallFailures.begin(),
            package.workshopInstallFailures.end(), [&](const auto& failure) {
                return ContainsInsensitive(failure.sourceId, query) ||
                    ContainsInsensitive(failure.externalItemId, query) ||
                    ContainsInsensitive(failure.version, query) ||
                    ContainsInsensitive(failure.error, query);
            });
    }

    [[nodiscard]] bool MatchesFilter(
        const InstalledWidgetPackageSnapshot& package) const
    {
        if (!permissionPackage.empty() && package.packageId == permissionPackage)
            return true;
        switch (filter)
        {
        case PackageFilter::Installed:
            if (!IsInstalledPackage(package))
                return false;
            break;
        case PackageFilter::Disabled:
            if (!IsDisabledPackage(package))
                return false;
            break;
        case PackageFilter::Included:
            if (!IsIncludedPackage(package))
                return false;
            break;
        case PackageFilter::Historical:
            if (!package.historicalBuiltin) return false;
            break;
        case PackageFilter::Development:
            if (!IsDevelopmentPackage(package))
                return false;
            break;
        case PackageFilter::All:
        default:
            break;
        }
        return MatchesQuery(package);
    }

    [[nodiscard]] static bool IsIncludedPackage(
        const InstalledWidgetPackageSnapshot& package) noexcept
    {
        return package.builtIn && !package.historicalBuiltin;
    }

    [[nodiscard]] static bool IsInstalledPackage(
        const InstalledWidgetPackageSnapshot& package) noexcept
    {
        return !IsDisabledPackage(package) &&
            (package.hasInstalledVersion || package.canUninstall ||
                !package.workshopInstallFailures.empty());
    }

    [[nodiscard]] static bool IsDisabledPackage(
        const InstalledWidgetPackageSnapshot& package) noexcept
    {
        return !package.historicalBuiltin && package.canEnable && !package.enabled;
    }

    [[nodiscard]] static bool IsDevelopmentPackage(
        const InstalledWidgetPackageSnapshot& package) noexcept
    {
        return package.canUseDevelopmentOverride || package.development ||
            std::any_of(package.invalidSources.begin(),
                package.invalidSources.end(), [](const auto& source) {
                    return source.development;
                });
    }

    [[nodiscard]] std::size_t PackageCount() const noexcept
    {
        return packages.size();
    }

    [[nodiscard]] std::size_t InstalledPackageCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(
            packages.begin(), packages.end(), IsInstalledPackage));
    }

    [[nodiscard]] std::size_t DevelopmentPackageCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(
            packages.begin(), packages.end(), IsDevelopmentPackage));
    }

    [[nodiscard]] std::size_t IncludedPackageCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(
            packages.begin(), packages.end(), IsIncludedPackage));
    }

    [[nodiscard]] muxc::Border MakePackageTag(
        std::wstring text) const
    {
        auto tag = mux::Markup::XamlReader::Load(LR"(<Border
            xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
            Background="{ThemeResource SolidBackgroundFillColorTertiaryBrush}"
            BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}" />)").as<muxc::Border>();
        tag.Padding({8.0, 3.0, 8.0, 3.0});
        tag.BorderThickness({1.0, 1.0, 1.0, 1.0});
        tag.CornerRadius({5.0, 5.0, 5.0, 5.0});
        tag.HorizontalAlignment(mux::HorizontalAlignment::Left);
        tag.IsHitTestVisible(false);

        muxc::TextBlock label;
        label.Text(std::move(text));
        label.FontSize(12.0);
        label.TextWrapping(mux::TextWrapping::NoWrap);
        tag.Child(label);
        tag.Margin({0.0, 0.0, 6.0, 0.0});

        SetAutomation(tag, label.Text());
        return tag;
    }

    void PopulatePackageDescription(
        const muxc::RichTextBlock& descriptionRow,
        const InstalledWidgetPackageSnapshot& package,
        const std::shared_ptr<PackageInlineMetricsRefresh>& refresh) const
    {
        muxd::Paragraph paragraph;
        const auto appendTag = [&](std::wstring text) {
            const auto tag = MakePackageTag(std::move(text));
            const auto refreshMetrics = [refresh](const auto&, const auto&) {
                refresh->Queue();
            };
            tag.Loaded(refreshMetrics);
            tag.SizeChanged(refreshMetrics);
            muxd::InlineUIContainer container;
            container.Child(tag);
            paragraph.Inlines().Append(container);
        };
        if (IsInstalledPackage(package))
        {
            appendTag(L("app.settings.widgets_filter_installed", L"Installed"));
        }
        if (package.historicalBuiltin)
            appendTag(L("app.settings.widgets_filter_historical", L"Legacy built-in widgets"));
        if (IsIncludedPackage(package))
        {
            appendTag(L("app.settings.widgets_filter_builtin", L"Included"));
        }
        if (IsDevelopmentPackage(package))
        {
            appendTag(L(
                "app.settings.widgets_filter_development",
                L"Local development"));
        }
        if (!package.description.empty())
        {
            auto description = mux::Markup::XamlReader::Load(LR"(<Run
                xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                Foreground="{ThemeResource TextFillColorSecondaryBrush}" />)").as<muxd::Run>();
            description.Text((paragraph.Inlines().Size() == 0 ? L"" : L" ") +
                package.description);
            paragraph.Inlines().Append(description);
        }
        descriptionRow.Blocks().Clear();
        descriptionRow.Blocks().Append(paragraph);
        refresh->Queue();
        descriptionRow.Visibility(paragraph.Inlines().Size() == 0
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
    }

    void RefreshFilterItems()
    {
        const bool wasUpdating = updatingControls;
        updatingControls = true;
        const auto disabledCount = static_cast<std::size_t>(std::count_if(
            packages.begin(), packages.end(), IsDisabledPackage));
        const struct
        {
            muxc::RadioButton button;
            PackageFilter value;
            std::wstring label;
            std::size_t count;
        } items[] = {
            {allFilterButton, PackageFilter::All,
                L("app.settings.widgets_filter_all", L"All"), PackageCount()},
            {installedFilterButton, PackageFilter::Installed,
                L("app.settings.widgets_filter_installed", L"Installed"), InstalledPackageCount()},
            {disabledFilterButton, PackageFilter::Disabled,
                L("app.settings.widgets_disabled", L"Disabled"), disabledCount},
            {includedFilterButton, PackageFilter::Included,
                L("app.settings.widgets_filter_builtin", L"Included"), IncludedPackageCount()},
            {historicalFilterButton, PackageFilter::Historical,
                L("app.settings.widgets_filter_historical", L"Legacy built-in widgets"),
                static_cast<std::size_t>(std::count_if(packages.begin(), packages.end(),
                    [](const auto& package) { return package.historicalBuiltin; }))},
            {developmentFilterButton, PackageFilter::Development,
                L("app.settings.widgets_filter_development", L"Local development"), DevelopmentPackageCount()},
        };
        for (const auto& item : items)
            if (item.value == filter && item.count == 0)
            {
                filter = PackageFilter::All;
                break;
            }
        for (const auto& item : items)
        {
            const auto label = item.label + L" " + std::to_wstring(item.count);
            item.button.Content(winrt::box_value(label));
            item.button.Visibility(item.count ? mux::Visibility::Visible : mux::Visibility::Collapsed);
            item.button.IsChecked(item.count != 0 && filter == item.value);
            SetAutomation(item.button, label);
        }
        filterScroll.Visibility(packages.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        updatingControls = wasUpdating;
    }

    [[nodiscard]] const InstalledWidgetPackageSnapshot* FindPackage(
        std::wstring_view packageId) const noexcept
    {
        const auto found = std::find_if(packages.begin(), packages.end(),
            [packageId](const InstalledWidgetPackageSnapshot& package) {
                return package.packageId == packageId;
            });
        return found == packages.end() ? nullptr : &*found;
    }

    void OpenPermissionEditor(
        const InstalledWidgetPackageSnapshot& package)
    {
        if (closed || !active || !actions.editPermissions ||
            !actions.invoke || package.permissions.empty())
            return;

        WidgetPermissionEditorRequest editor;
        editor.packageId = package.packageId;
        editor.packageName = package.name;
        editor.author = package.author;
        editor.version = package.version;
        editor.sourceId = package.sourceId;
        editor.sourceExternalItemId = package.sourceExternalItemId;
        editor.scopeFingerprint = package.permissionScopeFingerprint;
        editor.nativeHelpers = package.nativeHelpers;
        editor.permissionState = package.permissionState;
        editor.canRevoke = package.canRevokePermissions;
        editor.permissions = package.permissions;
        editor.declaredNetworkDomains = package.declaredNetworkDomains;
        if (package.permissionState == WidgetPackagePermissionState::Pending ||
            package.permissionState == WidgetPackagePermissionState::Denied)
        {
            for (auto& permission : editor.permissions)
                permission.granted = permission.required ||
                    !permission.requiresConsent;
        }

        const std::uint64_t requestGeneration = generation;
        const std::uint64_t requestActivation =
            callbackGate->activation.load(std::memory_order_acquire);
        const std::shared_ptr<CallbackGenerationGate> gate = callbackGate;
        const auto invoke = actions.invoke;
        WidgetsPageRequest command;
        command.command = WidgetsPageCommand::SetPermissionDecision;
        command.packageId = package.packageId;
        command.version = package.version;
        command.sourceId = package.sourceId;
        command.externalItemId = package.sourceExternalItemId;
        command.scopeFingerprint = package.permissionScopeFingerprint;
        actions.editPermissions(requestGeneration, std::move(editor),
            [gate, invoke, requestGeneration, requestActivation,
                command = std::move(command)](
                    WidgetPermissionEditorResult result) mutable {
                if (!invoke ||
                    result.action == WidgetPermissionEditorAction::Cancel ||
                    gate->closed.load(std::memory_order_acquire) ||
                    !gate->active.load(std::memory_order_acquire) ||
                    gate->generation.load(std::memory_order_acquire) !=
                        requestGeneration ||
                    gate->activation.load(std::memory_order_acquire) !=
                        requestActivation)
                    return;
                command.permissionState =
                    result.action == WidgetPermissionEditorAction::Revoke
                    ? WidgetPackagePermissionState::Denied
                    : WidgetPackagePermissionState::Granted;
                command.grantedPermissions =
                    std::move(result.grantedPermissions);
                command.nativeAcknowledged = result.nativeAcknowledged;
                command.grantedNetworkDomains =
                    std::move(result.grantedNetworkDomains);
                invoke(requestGeneration, std::move(command));
            });
    }

    muxc::TextBlock MakeSecondaryText(std::wstring_view text) const
    {
        muxc::TextBlock block;
        block.Text(std::wstring(text));
        block.Opacity(0.72);
        block.TextWrapping(mux::TextWrapping::Wrap);
        return block;
    }

    muxc::Button MakeActionButton(
        std::wstring text,
        std::wstring help = {}) const
    {
        muxc::Button button;
        button.Content(winrt::box_value(text));
        button.HorizontalAlignment(mux::HorizontalAlignment::Right);
        button.VerticalAlignment(mux::VerticalAlignment::Center);
        button.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
        button.UseSystemFocusVisuals(true);
        // Keep compact button borders aligned with device pixels at mixed DPI.
        button.UseLayoutRounding(true);
        SetAutomation(button, text, help);
        return button;
    }

    static std::wstring FormatValues(
        std::wstring format,
        std::initializer_list<std::wstring_view> values)
    {
        for (const std::wstring_view value : values)
        {
            const std::size_t placeholder = format.find(L"%s");
            if (placeholder == std::wstring::npos)
            {
                if (!format.empty()) format += L" ";
                format.append(value);
                continue;
            }
            format.replace(placeholder, 2, value);
        }
        return format;
    }

    static std::wstring FormatCount(
        std::wstring format, std::size_t count)
    {
        const std::size_t marker = format.find(L"%d");
        if (marker != std::wstring::npos)
            format.replace(marker, 2, std::to_wstring(count));
        return format;
    }

    [[nodiscard]] std::wstring AgentSkillTargetLabel(
        WidgetAgentSkillTargetKind kind) const
    {
        switch (kind)
        {
        case WidgetAgentSkillTargetKind::Shared:
            return L("app.settings.widgets_skill_shared",
                L"Shared Agent Skills (recommended)");
        case WidgetAgentSkillTargetKind::Codex:
            return L"Codex";
        case WidgetAgentSkillTargetKind::ClaudeCode:
            return L("app.settings.widgets_skill_claude_separate",
                L"Claude Code (install separately)");
        case WidgetAgentSkillTargetKind::GrokBuild:
            return L"Grok Build";
        case WidgetAgentSkillTargetKind::GitHubCopilot:
            return L"GitHub Copilot";
        case WidgetAgentSkillTargetKind::Antigravity:
            return L"Antigravity";
        default:
            return L"Agent Skills";
        }
    }

    [[nodiscard]] std::wstring AgentSkillStateLabel(
        WidgetAgentSkillInstallState state) const
    {
        switch (state)
        {
        case WidgetAgentSkillInstallState::NotInstalled:
            return L("app.settings.widgets_skill_not_installed",
                L"Not installed");
        case WidgetAgentSkillInstallState::UpdateAvailable:
            return L("app.settings.widgets_skill_update_available",
                L"Update available");
        case WidgetAgentSkillInstallState::Current:
            return L("app.settings.widgets_skill_current", L"Up to date");
        case WidgetAgentSkillInstallState::Unavailable:
        default:
            return L("app.settings.widgets_skill_unavailable",
                L"Unavailable");
        }
    }

    [[nodiscard]] static int AgentSkillTargetBit(
        WidgetAgentSkillTargetKind kind) noexcept
    {
        return 1 << static_cast<int>(kind);
    }

    [[nodiscard]] std::wstring BuildErrorCopyText() const
    {
        std::wstring text;
        for (const auto& error : errors)
        {
            text += L"[" + error.key + L"]\n";
            text += error.message + L"\n\n";
        }
        return text;
    }

    [[nodiscard]] std::wstring BuildDiagnosticsCopyText() const
    {
        std::wstring text;
        const auto appendViewNodes = [&text](std::wstring_view surface,
                                             const auto& nodes) {
            for (const auto& node : nodes)
            {
                text += L"view[" + std::wstring(surface) +
                    L"] depth=" + std::to_wstring(node.depth) +
                    L", type=" + node.type + L", key=" + node.key;
                if (!node.debugName.empty())
                    text += L", debugName=" + node.debugName;
                if (!node.testId.empty())
                    text += L", testId=" + node.testId;
                text += L", frame=" + std::to_wstring(node.x) + L"," +
                    std::to_wstring(node.y) + L"," +
                    std::to_wstring(node.width) + L"," +
                    std::to_wstring(node.height) + L"\n";
            }
        };
        for (const auto& diagnostic : diagnostics)
        {
            text += L"[" + diagnostic.instanceId + L"] " +
                diagnostic.displayName + L"\n";
            text += std::wstring(L"valid=") +
                (diagnostic.valid ? L"true" : L"false") +
                L", manifest=" +
                (diagnostic.hasManifest ? L"true" : L"false") + L"\n";
            text += L"permissions=";
            for (std::size_t index = 0;
                 index < diagnostic.permissions.size(); ++index)
            {
                if (index != 0) text += L",";
                text += diagnostic.permissions[index];
            }
            text += L"\n";
            if (!diagnostic.lastError.empty())
                text += L"lastError=" + diagnostic.lastError + L"\n";
            for (const auto& log : diagnostic.recentLogs)
                text += log.level + L": " + log.message + L"\n";
            appendViewNodes(L"desktop", diagnostic.desktopViewNodes);
            appendViewNodes(diagnostic.auxiliarySurface.empty()
                    ? std::wstring_view(L"auxiliary")
                    : std::wstring_view(diagnostic.auxiliarySurface),
                diagnostic.auxiliaryViewNodes);
            text += L"\n";
        }
        return text;
    }

    void AddDevelopmentOverrideRow(
        const InstalledWidgetPackageSnapshot& package)
    {
        muxc::Expander row;
        row.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        row.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        row.IsExpanded(false);
        muxc::StackPanel header;
        header.Spacing(3.0);
        muxc::TextBlock name;
        name.Text(package.name.empty() ? package.packageId : package.name);
        name.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        name.TextWrapping(mux::TextWrapping::Wrap);
        header.Children().Append(name);
        const std::wstring metadata = JoinMetadata(
            {package.version, package.packageId, package.sourceName});
        if (!metadata.empty())
            header.Children().Append(MakeSecondaryText(metadata));
        row.Header(header);

        muxc::StackPanel body;
        body.Spacing(8.0);
        body.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        if (!package.description.empty())
            body.Children().Append(MakeSecondaryText(package.description));

        if (developerOverridesVisible &&
            package.canUseDevelopmentOverride)
        {
            muxc::ToggleSwitch development;
            development.IsOn(package.developmentOverrideActive);
            development.HorizontalAlignment(
                mux::HorizontalAlignment::Right);
            development.UseSystemFocusVisuals(true);
            SetAutomation(development,
                L("app.settings.widgets_development",
                    L"Development version"),
                L("settings.developer.overrides.description",
                    L"Use the local development source."));
            HookToggled(development,
                [this, development, packageId = package.packageId](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    if (updatingControls || closed || !active)
                        return;
                    WidgetsPageRequest request;
                    request.command =
                        WidgetsPageCommand::SetDevelopmentOverride;
                    request.packageId = packageId;
                    request.enabled = development.IsOn();
                    Emit(std::move(request));
                },
                developerRevokers);
            presenter_controls::SettingRow developmentRow;
            developmentRow.Initialize(development, 180.0);
            developmentRow.SetControlAlignment(
                mux::HorizontalAlignment::Right);
            developmentRow.SetText(L(
                    "app.settings.widgets_development",
                    L"Development version"),
                L("settings.developer.overrides.description",
                    L"Use the local development source."));
            body.Children().Append(developmentRow.root);
            if (!firstDeveloperOverrideTarget)
                firstDeveloperOverrideTarget = development;
        }
        else
        {
            body.Children().Append(MakeSecondaryText(L(
                package.developmentOverrideActive
                    ? "app.settings.widgets_development_active"
                    : "app.settings.widgets_development_inactive",
                package.developmentOverrideActive
                    ? L"Development version active"
                    : L"Development version inactive")));
        }

        row.Content(body);
        StretchExpanderBody(row, body);
        SetAutomation(row, name.Text(), package.description);
        if (!firstDeveloperOverrideTarget)
            firstDeveloperOverrideTarget = row;
        developerOverrideRows.Children().Append(row);
    }

    void AddDiagnosticRow(
        const WidgetRuntimeDiagnosticSnapshot& diagnostic,
        const muxc::StackPanel& rows,
        bool allowReload,
        std::vector<std::function<void()>>& revokers,
        mux::FrameworkElement& firstTarget)
    {
        muxc::Expander disclosure;
        disclosure.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        disclosure.HorizontalContentAlignment(
            mux::HorizontalAlignment::Stretch);
        muxc::StackPanel header;
        header.Spacing(3.0);
        muxc::TextBlock name;
        name.Text(diagnostic.displayName.empty()
                ? diagnostic.instanceId
                : diagnostic.displayName);
        name.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        name.TextWrapping(mux::TextWrapping::Wrap);
        header.Children().Append(name);
        header.Children().Append(MakeSecondaryText(JoinMetadata(
            {diagnostic.instanceId, diagnostic.packageId})));
        disclosure.Header(header);

        muxc::StackPanel body;
        body.Spacing(7.0);
        body.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        const std::wstring validity = L(diagnostic.valid
                ? "app.settings.valid" : "app.settings.invalid",
            diagnostic.valid ? L"Valid" : L"Invalid");
        const std::wstring manifest = L(diagnostic.hasManifest
                ? "app.settings.yes" : "app.settings.no",
            diagnostic.hasManifest ? L"Yes" : L"No");
        body.Children().Append(MakeSecondaryText(FormatValues(
            L("app.settings.debug_status_manifest",
                L"Status: %s | Manifest: %s"),
            {validity, manifest})));
        if (!diagnostic.scriptPath.empty())
        {
            body.Children().Append(MakeSecondaryText(FormatValues(
                L("app.settings.debug_script", L"Script: %s"),
                {diagnostic.scriptPath})));
        }
        std::wstring permissions;
        for (const std::wstring& permission : diagnostic.permissions)
        {
            if (!permissions.empty()) permissions += L", ";
            permissions += permission;
        }
        body.Children().Append(MakeSecondaryText(FormatValues(
            L("app.settings.debug_permissions", L"Permissions: %s"),
            {permissions.empty()
                    ? L("app.settings.none", L"(None)")
                    : permissions})));
        if (!diagnostic.lastError.empty())
        {
            body.Children().Append(MakeSecondaryText(FormatValues(
                L("app.settings.debug_last_error",
                    L"Most Recent Error: %s"),
                {diagnostic.lastError})));
        }
        if (!diagnostic.recentLogs.empty())
        {
            muxc::TextBlock logsTitle;
            logsTitle.Text(L("app.settings.recent_logs", L"Recent Logs"));
            logsTitle.FontWeight(
                winrt::Windows::UI::Text::FontWeights::SemiBold());
            body.Children().Append(logsTitle);
            for (const auto& log : diagnostic.recentLogs)
            {
                std::wstring text;
                if (!log.level.empty())
                    text = L"[" + log.level + L"] ";
                text += log.message;
                body.Children().Append(MakeSecondaryText(text));
            }
        }

        if (allowReload)
        {
            muxc::Button reload = MakeActionButton(
                L("app.settings.reload", L"Reload"),
                diagnostic.instanceId);
            reload.HorizontalAlignment(mux::HorizontalAlignment::Right);
            reload.Width(96.0);
            reload.IsEnabled(static_cast<bool>(
                actions.reloadWidgetInstance));
            HookClick(reload,
                [this, instanceId = diagnostic.instanceId](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    if (!closed && active &&
                        actions.reloadWidgetInstance)
                    {
                        actions.reloadWidgetInstance(
                            generation, instanceId);
                    }
                },
                revokers);
            body.Children().Append(reload);
        }

        disclosure.Content(body);
        StretchExpanderBody(disclosure, body);
        SetAutomation(disclosure, name.Text(), diagnostic.lastError);
        if (!firstTarget)
            firstTarget = disclosure;
        rows.Children().Append(disclosure);
    }

    std::wstring AgentSkillEditionLabel(bool basic) const
    {
        return basic ? L("app.settings.widgets_skill_edition_basic", L"Basic guidance only")
                     : L("app.settings.widgets_skill_edition_full", L"Full");
    }

    void RenderAgentSkillRows(bool control)
    {
        auto& skills = control ? controlAgentSkills : agentSkills;
        auto& applyButton = control ? controlSkillApplyButton : agentSkillApplyButton;
        auto& refreshButton = control ? controlSkillRefreshButton : agentSkillRefreshButton;
        auto& actionsRow = control ? controlSkillActionsRow : agentSkillActionsRow;
        auto& rows = control ? controlSkillRows : agentSkillRows;
        auto& firstTarget = control ? firstControlSkillTarget : firstDeveloperOverrideTarget;
        auto& statusError = control ? controlAgentSkillStatusError : agentSkillStatusError;
        auto& actionStatus = control ? controlAgentSkillActionStatus : developerActionStatus;
        auto& revokers = control ? controlSkillRevokers : developerRevokers;
        if (control) Revoke(revokers);
        rows.Children().Clear();
        firstTarget = nullptr;
        int pendingTargets = 0;
        int updateTargets = 0;
        std::wstring targetsToRemove;
        bool selectionChanges = false;
        bool selectedTargetUnavailable = false;
        unsigned int latestRevision = 0;
        for (const auto& skill : skills)
        {
            latestRevision = std::max(
                latestRevision, skill.bundledRevision);
            const bool needsInstall =
                skill.state == WidgetAgentSkillInstallState::NotInstalled ||
                skill.state ==
                    WidgetAgentSkillInstallState::UpdateAvailable;
            if ((skill.selected && needsInstall) ||
                (!skill.selected && skill.installed))
            {
                ++pendingTargets;
            }
            if (skill.selected && skill.installed && skill.state ==
                    WidgetAgentSkillInstallState::UpdateAvailable)
            {
                ++updateTargets;
                selectionChanges |= !control && skill.installedRevision != 0 &&
                    skill.installedBasicEdition != agentSkillBasicEdition;
            }
            if (skill.selected != skill.installed)
                selectionChanges = true;
            if (!skill.selected && skill.installed)
            {
                if (!targetsToRemove.empty()) targetsToRemove += L", ";
                targetsToRemove += AgentSkillTargetLabel(skill.kind);
            }
            if (skill.selected && skill.state ==
                    WidgetAgentSkillInstallState::Unavailable)
            {
                selectedTargetUnavailable = true;
            }
        }
        const bool selectionApplied = !skills.empty() &&
            pendingTargets == 0 && !selectedTargetUnavailable;
        const bool updateOnly = updateTargets > 0 &&
            !selectionChanges && !selectedTargetUnavailable;
        const std::wstring applyLabel = pendingTargets > 0
            ? updateOnly
                ? L("app.settings.widgets_update", L"Update")
                : L("app.settings.widgets_skill_sync_all",
                    L"Apply Selection")
            : selectionApplied
                ? L("app.settings.widgets_skill_all_current",
                    L"Selection Applied")
                : L("app.settings.widgets_skill_unavailable",
                    L"Unavailable");
        applyButton.Content(winrt::box_value(applyLabel));
        applyButton.IsEnabled(pendingTargets != 0 && !selectedTargetUnavailable &&
            static_cast<bool>(actions.invoke));
        refreshButton.IsEnabled(static_cast<bool>(actions.invoke));
        if (!control)
            agentSkillEditionSelector.IsEnabled(refreshButton.IsEnabled());
        const std::wstring latestVersion = latestRevision == 0
            ? L"—" : std::to_wstring(latestRevision);
        actionsRow.SetText(L(
            "app.settings.widgets_skill_all_agents",
            L"Installation targets"), !targetsToRemove.empty()
                ? L("app.settings.widgets_uninstall", L"Uninstall") + L" · " + targetsToRemove
                : FormatValues(L(
                "app.settings.widgets_skill_latest_version",
                L"Latest version %s"), {latestVersion}));
        SetAutomation(applyButton, applyLabel,
            actionsRow.help.Text());

        for (const auto& skill : skills)
        {
            muxc::CheckBox selected;
            selected.IsChecked(skill.selected);
            selected.IsEnabled(static_cast<bool>(actions.invoke));
            selected.HorizontalAlignment(mux::HorizontalAlignment::Left);
            selected.UseSystemFocusVisuals(true);
            const std::wstring label = AgentSkillTargetLabel(skill.kind);
            selected.Content(winrt::box_value(label));
            std::wstring version;
            if (skill.installed && skill.installedRevision != 0)
            {
                version = FormatValues(L(
                    "app.settings.widgets_skill_installed_version",
                    L"Installed version %s"), {std::to_wstring(skill.installedRevision)});
                if (!control)
                {
                    version = JoinMetadata(
                        {AgentSkillEditionLabel(skill.installedBasicEdition), version});
                }
            }
            const bool switchingEdition = !control && skill.selected &&
                skill.installedRevision != 0 &&
                skill.installedBasicEdition != agentSkillBasicEdition &&
                skill.state == WidgetAgentSkillInstallState::UpdateAvailable;
            const std::wstring stateAndPath = JoinMetadata(
                {switchingEdition
                     ? L("app.settings.widgets_skill_edition_change", L"Edition change pending")
                     : AgentSkillStateLabel(skill.state), version,
                 skill.targetPath});
            SetAutomation(selected, label, stateAndPath);
            HookClick(selected,
                [this, control, selected, bit = AgentSkillTargetBit(skill.kind)](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    if (updatingControls || closed || !active)
                        return;
                    int mask = control ? controlAgentSkillTargetMask : agentSkillTargetMask;
                    const auto checked = selected.IsChecked();
                    if (checked && checked.Value())
                        mask |= bit;
                    else
                        mask &= ~bit;
                    WidgetsPageRequest request;
                    request.command =
                        control ? WidgetsPageCommand::SetControlAgentSkillTargetSelection
                            : WidgetsPageCommand::SetAgentSkillTargetSelection;
                    request.agentSkillTargetMask = mask;
                    Emit(std::move(request));
                },
                revokers);
            muxc::StackPanel row;
            row.Spacing(2);
            row.Children().Append(selected);
            auto details = MakeSecondaryText(stateAndPath);
            details.Margin({28, 0, 0, 0});
            details.IsTextSelectionEnabled(true);
            row.Children().Append(details);
            rows.Children().Append(row);
            if (!firstTarget)
                firstTarget = selected;
        }
        if (!statusError.empty())
            rows.Children().Append(
                MakeSecondaryText(statusError));
        if (!actionStatus.empty())
            rows.Children().Append(
                MakeSecondaryText(actionStatus));

    }

    void RenderDeveloperRows()
    {
        Revoke(developerRevokers);
        agentSkillRows.Children().Clear();
        cliRows.Children().Clear();
        developerErrorRows.Children().Clear();
        developerOverrideRows.Children().Clear();
        developerDiagnosticRows.Children().Clear();
        firstDeveloperOverrideTarget = nullptr;
        firstDeveloperDiagnosticTarget = nullptr;

        RenderAgentSkillRows(false);

        developmentWorkspacePath.Text(developmentWorkspace);
        openDevelopmentFolderButton.IsEnabled(
            static_cast<bool>(actions.invoke));
        developmentWorkspaceRow.SetText(L(
            "app.settings.widgets_authoring_folder",
            L"Development components folder"));

        const auto addCliRow = [this](std::string_view labelKey,
                                           std::wstring_view fallback,
                                           std::wstring text) {
            muxc::TextBox value;
            value.Text(text);
            value.IsReadOnly(true);
            value.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            value.MinWidth(80.0);
            value.UseSystemFocusVisuals(true);
            muxc::Button copy = MakeActionButton(L(
                "app.settings.widgets_copy_command", L"Copy"));
            copy.HorizontalAlignment(mux::HorizontalAlignment::Right);
            muxc::Grid controls;
            controls.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            controls.ColumnSpacing(8.0);
            muxc::ColumnDefinition valueColumn;
            valueColumn.Width(mux::GridLengthHelper::FromValueAndType(
                1.0, mux::GridUnitType::Star));
            muxc::ColumnDefinition copyColumn;
            copyColumn.Width(mux::GridLengthHelper::Auto());
            controls.ColumnDefinitions().Append(valueColumn);
            controls.ColumnDefinitions().Append(copyColumn);
            controls.Children().Append(value);
            muxc::Grid::SetColumn(copy, 1);
            controls.Children().Append(copy);
            HookClick(copy,
                [this, text = std::move(text)](
                    const winrt::Windows::Foundation::IInspectable& sender,
                    const mux::RoutedEventArgs&) {
                    const auto button = sender.as<muxc::Button>();
                    const auto label = CopyText(text)
                        ? L("app.settings.widgets_cli_copied", L"Copied.")
                        : L("quickNav.copyFailed", L"Copy failed; try again");
                    button.Content(winrt::box_value(label));
                    SetAutomation(button, label);
                },
                developerRevokers);
            presenter_controls::SettingRow row;
            row.Initialize(controls);
            row.SetText(L(labelKey, fallback));
            cliRows.Children().Append(row.root);
        };
        if (!componentCliPath.empty())
        {
            std::wstring helpCommand = L"& '";
            for (const wchar_t character : componentCliPath)
            {
                if (character == L'\'') helpCommand.push_back(L'\'');
                helpCommand.push_back(character);
            }
            helpCommand += L"' --help";
            addCliRow("app.settings.widgets_cli_path", L"CLI path", componentCliPath);
            addCliRow("app.settings.widgets_cli_help", L"Help command", std::move(helpCommand));
        }

        developerPublishCard.root.Visibility(developerPublisherAvailable
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        publishWorkspaceButton.IsEnabled(developerPublisherAvailable &&
            static_cast<bool>(actions.invoke));

        const std::size_t fluentCount = fluentIconsGrid.Items().Size();
        const std::size_t fontAwesomeCount =
            fontAwesomeIconsGrid.Items().Size();
        fluentIconsCount.Text(fluentCount == 0
                ? L("app.settings.fluent_not_found",
                    L"No usable Fluent Regular glyphs found.")
                : FormatCount(L("app.settings.fluent_valid_chars",
                    L"Available characters: %d"), fluentCount));
        fontAwesomeIconsCount.Text(fontAwesomeCount == 0
                ? L("app.settings.fa_not_found",
                    L"No usable Font Awesome glyphs found.")
                : FormatCount(L("app.settings.fa_valid_chars",
                    L"Available characters: %d"), fontAwesomeCount));

        const std::wstring errorLabel = FormatCount(L(
            "app.settings.error_count", L"Error Log: %d"), errors.size());
        developerErrorActionsRow.SetText(errorLabel);
        copyAllErrorsButton.IsEnabled(!errors.empty());
        clearAllErrorsButton.IsEnabled(!errors.empty() &&
            static_cast<bool>(actions.invoke));
        if (errors.empty())
        {
            developerErrorRows.Children().Append(MakeSecondaryText(L(
                "app.settings.no_widget_errors",
                L"No widget error records.")));
        }
        else
        {
            for (const auto& error : errors)
            {
                const std::wstring text =
                    L"[" + error.key + L"]\n" + error.message;
                muxc::Button item;
                muxc::TextBlock itemText;
                itemText.Text(text);
                itemText.TextWrapping(mux::TextWrapping::Wrap);
                item.Content(itemText);
                item.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
                item.HorizontalContentAlignment(
                    mux::HorizontalAlignment::Left);
                item.UseSystemFocusVisuals(true);
                SetAutomation(item, text,
                    L("app.settings.copy_error",
                        L"Click to copy this error"));
                HookClick(item,
                    [text](const winrt::Windows::Foundation::IInspectable&,
                        const mux::RoutedEventArgs&) {
                        (void)CopyText(text);
                    },
                    developerRevokers);
                developerErrorRows.Children().Append(item);
            }
        }

        const std::wstring diagnosticLabel = FormatCount(L(
            "app.settings.widgets_diagnostic_count",
            L"Component diagnostics: %d"), diagnostics.size());
        developerDiagnosticActionsRow.SetText(diagnosticLabel);
        copyDiagnosticsButton.IsEnabled(!diagnostics.empty());
        if (diagnostics.empty())
        {
            developerDiagnosticRows.Children().Append(MakeSecondaryText(
                L("app.settings.no_widgets_loaded",
                    L"No Lua widgets are currently loaded.")));
        }
        else
        {
            for (const auto& diagnostic : diagnostics)
            {
                AddDiagnosticRow(diagnostic, developerDiagnosticRows, true,
                    developerRevokers, firstDeveloperDiagnosticTarget);
            }
        }
    }

    void RenderDebugRows()
    {
        Revoke(debugRevokers);
        debugDiagnosticRows.Children().Clear();
        firstDebugDiagnosticTarget = nullptr;
        if (diagnostics.empty())
        {
            debugDiagnosticRows.Children().Append(MakeSecondaryText(
                L("app.settings.no_widgets_loaded",
                    L"No Lua widgets are currently loaded.")));
            return;
        }
        for (const auto& diagnostic : diagnostics)
        {
            AddDiagnosticRow(diagnostic, debugDiagnosticRows, false,
                debugRevokers, firstDebugDiagnosticTarget);
        }
    }

    void AddPermissionControls(
        const InstalledWidgetPackageSnapshot& package,
        const muxc::StackPanel& body,
        std::vector<std::function<void()>>& revokers,
        muxc::Expander& permissionSection, mux::FrameworkElement& permissionTarget)
    {
        muxc::Expander permissionsExpander;
        permissionSection = permissionsExpander;
        permissionTarget = permissionsExpander;
        permissionsExpander.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        permissionsExpander.HorizontalContentAlignment(
            mux::HorizontalAlignment::Stretch);
        muxc::TextBlock permissionHeader;
        const std::wstring permissionState =
            PermissionStateText(package.permissionState);
        permissionHeader.Text(L("app.settings.widgets_permissions",
            L"Permissions") + L" · " + permissionState);
        permissionHeader.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        permissionHeader.TextWrapping(mux::TextWrapping::Wrap);
        permissionsExpander.Header(permissionHeader);

        muxc::StackPanel permissionBody;
        permissionBody.Spacing(7.0);
        permissionBody.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        const std::wstring stateText =
            L("app.settings.widgets_permission_state",
                L"Permission status") + L": " +
            permissionState;
        permissionBody.Children().Append(MakeSecondaryText(stateText));

        if (package.permissions.empty())
        {
            permissionBody.Children().Append(MakeSecondaryText(
                L("app.settings.widgets_no_permissions",
                    L"No additional access required")));
        }
        else
        {
            for (const WidgetPermissionSnapshot& permission :
                 package.permissions)
            {
                std::wstring label = permission.label;
                if (!permission.labelKey.empty())
                    label = L(permission.labelKey, label);
                if (label.empty())
                    label = permission.id;

                permissionBody.Children().Append(MakeSecondaryText(
                    std::wstring(permission.granted ? L"✓ " : L"○ ") +
                    label));
            }

            if (!package.declaredNetworkDomains.empty())
            {
                std::wstring domains = L(
                    "app.settings.widgets_network_domains",
                    L"Allowed network domains");
                domains += L": ";
                for (std::size_t index = 0;
                    index < package.declaredNetworkDomains.size(); ++index)
                {
                    if (index != 0)
                        domains += L", ";
                    domains += package.declaredNetworkDomains[index];
                }
                permissionBody.Children().Append(
                    MakeSecondaryText(domains));
            }

            muxc::Button manage = MakeActionButton(
                L("app.settings.widgets_manage_permissions",
                    L"Manage access"),
                L("app.settings.widgets_permission_required_notice",
                    L"Clearing required access pauses this component."));
            manage.IsEnabled(static_cast<bool>(actions.editPermissions) &&
                static_cast<bool>(actions.invoke));
            HookClick(manage,
                [this, packageId = package.packageId](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    const auto* current = FindPackage(packageId);
                    if (current)
                        OpenPermissionEditor(*current);
                },
                revokers);
            if (!firstPermissionTarget)
                firstPermissionTarget = manage;
            permissionTarget = manage;
            permissionBody.Children().Append(manage);
        }

        permissionsExpander.Content(permissionBody);
        StretchExpanderBody(permissionsExpander, permissionBody);
        SetAutomation(permissionsExpander,
            permissionHeader.Text(), stateText);
        AppendPackageDisclosure(body, permissionsExpander);
    }

    void AddInstanceControls(
        const InstalledWidgetPackageSnapshot& package,
        const muxc::StackPanel& body,
        std::vector<std::function<void()>>& revokers)
    {
        if (package.instances.empty())
            return;

        muxc::Expander instancesExpander;
        instancesExpander.HorizontalAlignment(
            mux::HorizontalAlignment::Stretch);
        instancesExpander.HorizontalContentAlignment(
            mux::HorizontalAlignment::Stretch);
        muxc::TextBlock header;
        header.Text(L("settings.widget.fields", L"Widget settings"));
        header.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        instancesExpander.Header(header);

        muxc::StackPanel rows;
        rows.Spacing(7.0);
        rows.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        for (const WidgetInstanceSnapshot& instance : package.instances)
        {
            muxc::StackPanel row;
            row.Spacing(4.0);
            row.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            muxc::TextBlock name;
            name.Text(instance.displayName.empty()
                    ? instance.instanceId
                    : instance.displayName);
            name.TextWrapping(mux::TextWrapping::Wrap);
            row.Children().Append(name);
            if (instance.settingsAvailable)
            {
                muxc::Button settings = MakeActionButton(
                    L("settings.widget.fields", L"Widget settings"),
                    L("settings.page.widget.description",
                        L"Adjust this widget's settings."));
                HookClick(settings,
                    [this, instanceId = instance.instanceId](
                        const winrt::Windows::Foundation::IInspectable&,
                        const mux::RoutedEventArgs&) {
                        if (!closed && active && actions.navigate)
                        {
                            actions.navigate(generation,
                                SettingsRoute::ForWidget(instanceId));
                        }
                    },
                    revokers);
                row.Children().Append(settings);
            }
            rows.Children().Append(row);
        }
        instancesExpander.Content(rows);
        StretchExpanderBody(instancesExpander, rows);
        SetAutomation(instancesExpander, header.Text());
        AppendPackageDisclosure(body, instancesExpander);
    }

    void AddLegacyPackageActions(
        const InstalledWidgetPackageSnapshot& package,
        const muxc::StackPanel& body,
        std::vector<std::function<void()>>& revokers,
        muxc::TextBlock& sourceIdText,
        std::vector<muxc::Button>& advancedActions)
    {
        const bool hasWorkshopItem = workshopAvailable &&
            !package.workshopExternalItemId.empty();
        const bool hasAdvancedAction = actions.invoke &&
            (package.canCreateDevelopmentProject ||
            package.canInstallDevelopmentSnapshot ||
            package.canPublishDevelopmentPackage ||
            package.canExportDevelopmentPackage ||
            !package.restorableVersions.empty() || hasWorkshopItem);
        muxc::StackPanel actionsPanel;
        actionsPanel.Spacing(7.0);
        actionsPanel.HorizontalAlignment(mux::HorizontalAlignment::Stretch);

        const auto appendTechnicalValue = [&](std::string_view labelKey,
                                               std::wstring_view fallback,
                                               std::wstring_view value) {
            if (!value.empty())
            {
                actionsPanel.Children().Append(MakeSecondaryText(
                    L(labelKey, fallback) + L": " + std::wstring(value)));
            }
        };
        appendTechnicalValue("app.settings.widgets_package_id",
            L"Component ID", package.packageId);
        sourceIdText = MakeSecondaryText(
            L("app.settings.widgets_provider_id", L"Source ID") + L": " +
            package.sourceId);
        sourceIdText.Visibility(package.sourceId.empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
        actionsPanel.Children().Append(sourceIdText);
        appendTechnicalValue("app.settings.widgets_permission_state",
            L"Permission status", PermissionStateText(
                package.permissionState));

        const auto makeCommand = [this, &package, &revokers,
                                  &advancedActions](
            WidgetsPageCommand command,
            std::string_view labelKey,
            std::wstring_view fallback,
            std::wstring version = {}) {
            muxc::Button button = MakeActionButton(
                L(labelKey, fallback), package.description);
            HookClick(button,
                [this, command, packageId = package.packageId,
                    version = std::move(version)](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    const auto* current = FindPackage(packageId);
                    if (!current)
                        return;
                    WidgetsPageRequest request;
                    request.command = command;
                    request.packageId = packageId;
                    request.sourceId = command ==
                            WidgetsPageCommand::OpenWorkshopItem
                        ? L"steam-workshop" : current->sourceId;
                    request.externalItemId = command ==
                            WidgetsPageCommand::OpenWorkshopItem
                        ? current->workshopExternalItemId
                        : current->sourceExternalItemId;
                    request.version = version;
                    Emit(std::move(request));
                },
                revokers);
            advancedActions.push_back(button);
            return button;
        };

        if (hasAdvancedAction && package.canCreateDevelopmentProject)
        {
            actionsPanel.Children().Append(makeCommand(
                WidgetsPageCommand::CreateDevelopmentProject,
                "app.settings.widgets_create_development",
                L"Create Development Version"));
        }
        if (hasAdvancedAction && package.canInstallDevelopmentSnapshot)
        {
            actionsPanel.Children().Append(makeCommand(
                WidgetsPageCommand::InstallDevelopmentSnapshot,
                "app.settings.widgets_install_managed",
                L"Install to Installed"));
        }
        if (hasAdvancedAction && !package.restorableVersions.empty())
        {
            muxc::Expander versions;
            versions.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            versions.HorizontalContentAlignment(
                mux::HorizontalAlignment::Stretch);
            versions.Header(winrt::box_value(L(
                "app.settings.widgets_old_versions",
                L"Restorable Older Versions")));
            muxc::StackPanel versionRows;
            versionRows.Spacing(6.0);
            versionRows.HorizontalAlignment(
                mux::HorizontalAlignment::Stretch);
            for (const auto& restorable : package.restorableVersions)
            {
                muxc::Button restore = makeCommand(
                    WidgetsPageCommand::RollbackPackage,
                    "app.settings.widgets_rollback_action",
                    L"Restore This Version", restorable.version);
                restore.Content(winrt::box_value(
                    L("app.settings.widgets_rollback_action",
                        L"Restore This Version") +
                    L" — " + restorable.version));
                versionRows.Children().Append(restore);
            }
            versions.Content(versionRows);
            StretchExpanderBody(versions, versionRows);
            actionsPanel.Children().Append(versions);
        }
        if (hasAdvancedAction && package.canExportDevelopmentPackage)
        {
            actionsPanel.Children().Append(makeCommand(
                WidgetsPageCommand::ExportDevelopmentPackage,
                "app.settings.widgets_export_package", L"Export standalone package"));
        }
        if (hasAdvancedAction && package.canPublishDevelopmentPackage)
        {
            actionsPanel.Children().Append(makeCommand(
                WidgetsPageCommand::PublishDevelopmentPackage,
                "app.settings.widgets_upload_steam", L"Upload to Steam"));
        }
        if (hasAdvancedAction && hasWorkshopItem)
        {
            actionsPanel.Children().Append(makeCommand(
                WidgetsPageCommand::OpenWorkshopItem,
                "app.settings.widgets_open_workshop_item",
                L"Open Workshop Page"));
        }

        // Already inside Technical details: keep a single disclosure boundary.
        body.Children().Append(actionsPanel);
    }

    [[nodiscard]] std::wstring PackageDisplayName(
        const InstalledWidgetPackageSnapshot& package) const
    {
        std::wstring displayName = package.name.empty()
            ? package.packageId : package.name;
        if (package.name.empty() &&
            !package.workshopInstallFailures.empty() &&
            !package.workshopInstallFailures.front().externalItemId.empty())
        {
            displayName = FormatValues(L(
                "app.settings.widgets_workshop_detected_item",
                L"Detected Workshop item %s"),
                {package.workshopInstallFailures.front().externalItemId});
        }
        return displayName;
    }

    std::wstring PackageMetadataText(const InstalledWidgetPackageSnapshot& package,
        std::wstring_view packageState, const muxc::TextBlock& block) const
    {
        const auto subscribers = package.workshopSubscriberAccounts.empty() ? std::wstring{} :
            FormatValues(L("app.settings.widgets_workshop_subscriber_accounts",
                L"Subscriber accounts: %s"), {package.workshopSubscriberAccounts});
        const std::initializer_list<std::wstring_view> parts{
            package.sourceName, packageState, subscribers};
        const auto full = JoinMetadata(parts);
        if (subscribers.empty()) return full;
        muxc::ToolTipService::SetToolTip(block, winrt::box_value(full));
        const auto width = block.ActualWidth();
        if (width <= 0.0) return full;

        muxc::TextBlock measure;
        measure.FontFamily(block.FontFamily());
        measure.FontSize(block.FontSize());
        measure.FontStretch(block.FontStretch());
        measure.FontStyle(block.FontStyle());
        measure.FontWeight(block.FontWeight());
        measure.CharacterSpacing(block.CharacterSpacing());
        measure.IsTextScaleFactorEnabled(block.IsTextScaleFactorEnabled());

        std::wstring result;
        std::wstring line;
        for (const auto part : parts)
        {
            if (part.empty()) continue;
            if (line.empty())
            {
                line = part;
                continue;
            }
            auto joined = JoinMetadata({line, part});
            measure.Text(joined);
            constexpr auto unconstrained = std::numeric_limits<float>::infinity();
            measure.Measure({unconstrained, unconstrained});
            if (measure.DesiredSize().Width <= width)
                line = std::move(joined);
            else
            {
                result += line + L'\n';
                line = part;
            }
        }
        return result + line;
    }

    void AddPackageRow(
        const InstalledWidgetPackageSnapshot& package,
        const muxc::StackPanel& targetRows)
    {
        muxc::Border row;
        row.Style(cardStyle);
        row.Padding({0, 0, 0, 0});
        std::vector<std::function<void()>> revokers;
        std::vector<muxc::Button> advancedActions;
        row.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        row.IsTabStop(true);
        row.UseSystemFocusVisuals(true);

        muxc::StackPanel primaryActions;
        primaryActions.Orientation(muxc::Orientation::Horizontal);
        primaryActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        primaryActions.Spacing(8.0);

        const bool showsVersionSelector = developerOverridesVisible &&
            package.canUseDevelopmentOverride;
        const std::wstring packageState = PackageStateText(
            package, showsVersionSelector);
        presenter_controls::SettingRow summaryRow;
        summaryRow.Initialize(primaryActions, 0.0);
        summaryRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        summaryRow.SetText(PackageDisplayName(package), PackageMetadataText(package, packageState, summaryRow.help));
        muxc::TextBlock name = summaryRow.label;
        name.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        name.TextWrapping(mux::TextWrapping::Wrap);
        muxc::TextBlock metadata = summaryRow.help;
        muxa::AutomationProperties::SetLiveSetting(metadata,
            muxa::Peers::AutomationLiveSetting::Polite);
        muxc::StackPanel body;
        body.Spacing(0.0);
        body.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        muxc::RichTextBlock descriptionRow;
        descriptionRow.MaxLines(2);
        descriptionRow.TextWrapping(mux::TextWrapping::Wrap);
        descriptionRow.TextTrimming(mux::TextTrimming::CharacterEllipsis);
        descriptionRow.IsTextSelectionEnabled(false);
        const auto descriptionRefresh = std::make_shared<PackageInlineMetricsRefresh>(descriptionRow);
        PopulatePackageDescription(descriptionRow, package, descriptionRefresh);
        descriptionRow.SizeChanged([descriptionRefresh](const auto&, const mux::SizeChangedEventArgs&) {
            descriptionRefresh->Queue();
        });
        muxc::Grid identity;
        identity.ColumnSpacing(12);
        muxc::ColumnDefinition identityName, identityState;
        const bool hasSubscribers = !package.workshopSubscriberAccounts.empty();
        identityState.Width(showsVersionSelector || hasSubscribers
            ? mux::GridLengthHelper::FromValueAndType(hasSubscribers ? 2.0 : 1.0, mux::GridUnitType::Star)
            : mux::GridLengthHelper::Auto());
        identity.ColumnDefinitions().Append(identityName);
        identity.ColumnDefinitions().Append(identityState);
        summaryRow.text.Children().Clear();
        identity.Children().Append(name);
        metadata.VerticalAlignment(mux::VerticalAlignment::Center);
        metadata.TextWrapping(showsVersionSelector && !hasSubscribers
            ? mux::TextWrapping::Wrap : mux::TextWrapping::NoWrap);
        if (showsVersionSelector || hasSubscribers)
            metadata.TextAlignment(mux::TextAlignment::Right);
        if (hasSubscribers)
        {
            metadata.TextTrimming(mux::TextTrimming::CharacterEllipsis);
            const auto token = metadata.SizeChanged([this, packageId = package.packageId, showsVersionSelector](
                const winrt::Windows::Foundation::IInspectable& sender, const mux::SizeChangedEventArgs& args) {
                if (closed || args.PreviousSize().Width == args.NewSize().Width) return;
                if (const auto* current = FindPackage(packageId))
                {
                    const auto block = sender.as<muxc::TextBlock>();
                    const auto state = PackageStateText(*current, showsVersionSelector);
                    block.Text(PackageMetadataText(*current, state, block));
                }
            });
            revokers.emplace_back([metadata, token] { metadata.SizeChanged(token); });
        }
        muxc::Grid::SetColumn(metadata, 1);
        identity.Children().Append(metadata);
        summaryRow.text.Children().Append(identity);
        muxc::StackPanel summary; summary.Spacing(8);
        summary.Children().Append(summaryRow.root);
        summary.Children().Append(descriptionRow);
        muxc::Border summaryCard; summaryCard.Padding({16, 16, 16, 16}); summaryCard.Child(summary);
        body.Children().Append(summaryCard);

        muxc::StackPanel detailsBody;
        detailsBody.Spacing(8.0);
        detailsBody.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        muxc::TextBlock version = MakeSecondaryText(
            L("app.settings.version", L"Version") + L": " +
            package.version);
        version.Visibility(package.version.empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
        detailsBody.Children().Append(version);
        muxc::TextBlock author = MakeSecondaryText(
            L("app.settings.author", L"Author") + L": " +
            package.author);
        author.Visibility(package.author.empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
        detailsBody.Children().Append(author);

        for (const auto& invalid : package.invalidSources)
        {
            detailsBody.Children().Append(MakeSecondaryText(JoinMetadata({
                invalid.sourceName, invalid.version,
                L("app.settings.invalid", L"Invalid")})));
            for (const auto& issue : invalid.issues)
            {
                std::wstring text;
                if (!issue.code.empty())
                    text = L"[" + issue.code + L"] ";
                text += issue.message;
                if (!text.empty())
                    detailsBody.Children().Append(MakeSecondaryText(text));
            }
        }
        for (const auto& failure : package.workshopInstallFailures)
        {
            detailsBody.Children().Append(MakeSecondaryText(JoinMetadata({
                L("app.settings.widgets_source_steam", L"Steam Workshop"),
                failure.version,
                L("app.settings.widgets_workshop_install_failed",
                    L"Workshop install failed")})));
            if (!failure.error.empty())
                detailsBody.Children().Append(MakeSecondaryText(failure.error));
            if (workshopAvailable)
            {
                muxc::StackPanel failureActions;
                failureActions.Orientation(muxc::Orientation::Horizontal);
                failureActions.HorizontalAlignment(
                    mux::HorizontalAlignment::Right);
                failureActions.Spacing(8.0);
                muxc::Button retry = MakeActionButton(L(
                    "app.settings.widgets_retry_install", L"Retry install"));
                HookClick(retry,
                    [this, packageId = package.packageId,
                        sourceId = failure.sourceId,
                        externalItemId = failure.externalItemId,
                        version = failure.version](const auto&, const auto&) {
                        WidgetsPageRequest request;
                        request.command =
                            WidgetsPageCommand::RetryWorkshopInstall;
                        request.packageId = packageId;
                        request.sourceId = sourceId;
                        request.externalItemId = externalItemId;
                        request.version = version;
                        Emit(std::move(request));
                    }, revokers);
                failureActions.Children().Append(retry);
                if (!failure.externalItemId.empty())
                {
                    muxc::Button open = MakeActionButton(L(
                        "app.settings.widgets_open_workshop_item",
                        L"Open Workshop page"));
                    HookClick(open,
                        [this, packageId = package.packageId,
                            sourceId = failure.sourceId,
                            externalItemId = failure.externalItemId,
                            version = failure.version](
                            const auto&, const auto&) {
                            WidgetsPageRequest request;
                            request.command =
                                WidgetsPageCommand::OpenWorkshopItem;
                            request.packageId = packageId;
                            request.sourceId = sourceId;
                            request.externalItemId = externalItemId;
                            request.version = version;
                            Emit(std::move(request));
                        }, revokers);
                    failureActions.Children().Append(open);
                }
                detailsBody.Children().Append(failureActions);
            }
        }

        muxc::Button enabledAction{nullptr};
        muxc::Button addAction{nullptr};
        if (package.canEnable || package.showAddToDesktop)
        {
            if (package.canEnable)
            {
                enabledAction = MakeActionButton(L(
                    package.enabled
                        ? "app.settings.widgets_disable"
                        : "app.settings.widgets_enable",
                    package.enabled ? L"Disable" : L"Enable"));
                HookClick(enabledAction,
                    [this, packageId = package.packageId](
                        const winrt::Windows::Foundation::IInspectable&,
                        const mux::RoutedEventArgs&) {
                        if (updatingControls || closed || !active)
                            return;
                        const auto* current = FindPackage(packageId);
                        if (!current || !current->canEnable)
                            return;
                        WidgetsPageRequest request;
                        request.command =
                            WidgetsPageCommand::SetPackageEnabled;
                        request.packageId = packageId;
                        request.enabled = !current->enabled;
                        Emit(std::move(request));
                    },
                    revokers);
                primaryActions.Children().Append(enabledAction);
            }
            if (package.showAddToDesktop)
            {
                addAction = MakeActionButton(
                    L("app.widget_preview.add_to_desktop",
                        L"Add to Desktop"));
                addAction.IsEnabled(package.canAddToDesktop);
                HookClick(addAction,
                    [this, packageId = package.packageId](
                        const winrt::Windows::Foundation::IInspectable&,
                        const mux::RoutedEventArgs&) {
                        WidgetsPageRequest request;
                        request.command =
                            WidgetsPageCommand::AddPackageToDesktop;
                        request.packageId = packageId;
                        Emit(std::move(request));
                    },
                    revokers);
                primaryActions.Children().Append(addAction);
            }
        }

        muxc::ComboBox versionSelector{nullptr};
        if (showsVersionSelector)
        {
            versionSelector = muxc::ComboBox{};
            versionSelector.MinWidth(144.0);
            versionSelector.MinHeight(32.0);
            versionSelector.VerticalAlignment(mux::VerticalAlignment::Center);
            versionSelector.UseSystemFocusVisuals(true);
            versionSelector.Items().Append(winrt::box_value(package.hasInstalledVersion
                ? L("app.settings.widgets_installed_version", L"Installed version")
                : L("app.settings.widgets_filter_builtin", L"Included")));
            versionSelector.Items().Append(winrt::box_value(L(
                "app.settings.widgets_development_version", L"Development version")));
            versionSelector.SelectedIndex(package.developmentOverrideActive ? 1 : 0);
            const auto token = versionSelector.SelectionChanged(
                [this, selector = versionSelector, packageId = package.packageId](
                    const auto&, const auto&) {
                    if (updatingControls || closed || !active)
                        return;
                    const auto* current = FindPackage(packageId);
                    const int selected = selector.SelectedIndex();
                    if (!current || !current->canEnable ||
                        !current->canUseDevelopmentOverride ||
                        (selected != 0 && selected != 1))
                        return;
                    const int activeVersion = current->developmentOverrideActive ? 1 : 0;
                    if (selected == activeVersion)
                        return;
                    // The host can reject the switch. Keep the displayed version
                    // tied to its latest snapshot until it confirms the change.
                    selector.SelectedIndex(activeVersion);
                    WidgetsPageRequest request;
                    request.command = WidgetsPageCommand::SetDevelopmentOverride;
                    request.packageId = packageId;
                    request.enabled = selected == 1;
                    Emit(std::move(request));
                });
            revokers.emplace_back([selector = versionSelector, token] {
                selector.SelectionChanged(token);
            });
            SetAutomation(versionSelector, L("app.settings.version", L"Version"));
            primaryActions.Children().InsertAt(0, versionSelector);
        }
        muxc::TextBlock sourceId{nullptr};
        muxc::Expander permissionSection{nullptr};
        mux::FrameworkElement permissionTarget{nullptr};
        if (package.valid)
        {
            // Instance settings and permissions are user tasks, not technical details.
            AddInstanceControls(package, body, revokers);
            AddPermissionControls(package, body, revokers, permissionSection, permissionTarget);
            muxc::TextBlock sourceIdText{nullptr};
            AddLegacyPackageActions(package, detailsBody, revokers,
                sourceIdText, advancedActions);
            sourceId = sourceIdText;
        }

        if (package.canUninstall && !package.builtIn)
        {
            muxc::Button uninstall = MakeActionButton(
                L("app.settings.widgets_uninstall", L"Uninstall"),
                L("app.settings.widgets_uninstall_confirm",
                    L"Remove this component from SnowDesktop."));
            uninstall.HorizontalAlignment(mux::HorizontalAlignment::Right);
            HookClick(uninstall,
                [this, packageId = package.packageId](
                    const winrt::Windows::Foundation::IInspectable&,
                    const mux::RoutedEventArgs&) {
                    const auto* current = FindPackage(packageId);
                    if (!current)
                        return;
                    RequestUninstall(packageId, PackageDisplayName(*current),
                        !current->workshopExternalItemId.empty());
                },
                revokers);
            detailsBody.Children().Append(uninstall);
        }

        muxc::Expander details{nullptr};
        if (detailsBody.Children().Size() != 0)
        {
            details = muxc::Expander{};
            details.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            details.HorizontalContentAlignment(
                mux::HorizontalAlignment::Stretch);
            details.IsExpanded(false);
            const std::wstring detailsText = L(
                "app.settings.widgets_technical_details",
                L"Technical Details");
            details.Header(winrt::box_value(detailsText));
            details.Content(detailsBody);
            StretchExpanderBody(details, detailsBody);
            SetAutomation(details, detailsText);
            AppendPackageDisclosure(body, details);
        }

        row.Child(body);
        SetAutomation(row, name.Text(), package.description);
        muxa::AutomationProperties::SetItemStatus(row, packageState);
        if (!firstPackageTarget)
            firstPackageTarget = row;
        if (IsIncludedPackage(package) && !firstIncludedPackageTarget)
            firstIncludedPackageTarget = row;
        targetRows.Children().Append(row);
        packageRowBindings.push_back(PackageRowBinding{
            package.packageId, row, name, metadata, descriptionRow, descriptionRefresh,
            version, author, sourceId, enabledAction, addAction,
            versionSelector,
            std::move(advancedActions), std::move(revokers), details, permissionSection, permissionTarget});
    }

    void RequestUninstall(
        const std::wstring& packageId,
        const std::wstring& displayName,
        bool workshop)
    {
        if (closed || !active || !actions.confirm || !actions.invoke)
            return;

        const std::uint64_t requestGeneration = generation;
        const std::uint64_t requestActivation =
            callbackGate->activation.load(std::memory_order_acquire);
        const std::wstring title =
            L("app.settings.widgets_uninstall", L"Uninstall") +
            (displayName.empty() ? std::wstring{} : L" — " + displayName);
        const std::wstring message = L(workshop
                ? "app.settings.widgets_uninstall_workshop_confirm"
                : "app.settings.widgets_uninstall_confirm",
            workshop
                ? L"This removes the local copy. When Steam is online and the current account is subscribed, it also cancels that account's subscription. The component returns when a subscribed account signs in."
                : L"Uninstall this component? Its desktop instances will stop.");
        const std::wstring primaryButtonText = L("app.settings.widgets_uninstall", L"Uninstall");
        const std::shared_ptr<CallbackGenerationGate> gate = callbackGate;
        const auto invoke = actions.invoke;

        actions.confirm(requestGeneration, title, message,
            primaryButtonText,
            [gate, invoke, requestGeneration, requestActivation,
                packageId](bool confirmed) {
                if (!confirmed || !invoke ||
                    gate->closed.load(std::memory_order_acquire) ||
                    !gate->active.load(std::memory_order_acquire) ||
                    gate->generation.load(std::memory_order_acquire) !=
                        requestGeneration ||
                    gate->activation.load(std::memory_order_acquire) !=
                        requestActivation)
                {
                    return;
                }
                WidgetsPageRequest request;
                request.command = WidgetsPageCommand::UninstallPackage;
                request.packageId = packageId;
                invoke(requestGeneration, std::move(request));
            });
    }

    [[nodiscard]] static bool HasOnlyInlinePackageStateChanges(
        const InstalledWidgetPackageSnapshot& previous,
        const InstalledWidgetPackageSnapshot& current)
    {
        InstalledWidgetPackageSnapshot previousStructure = previous;
        InstalledWidgetPackageSnapshot currentStructure = current;
        previousStructure.enabled = currentStructure.enabled = false;
        previousStructure.active = currentStructure.active = false;
        previousStructure.canAddToDesktop =
            currentStructure.canAddToDesktop = false;
        previousStructure.developmentOverrideActive =
            currentStructure.developmentOverrideActive = false;
        previousStructure.name = currentStructure.name = {};
        previousStructure.description = currentStructure.description = {};
        previousStructure.version = currentStructure.version = {};
        previousStructure.author = currentStructure.author = {};
        previousStructure.sourceId = currentStructure.sourceId = {};
        previousStructure.sourceName = currentStructure.sourceName = {};
        previousStructure.sourceExternalItemId =
            currentStructure.sourceExternalItemId = {};
        previousStructure.development = currentStructure.development = false;
        return previousStructure == currentStructure;
    }

    [[nodiscard]] std::vector<std::wstring> VisiblePackageIds(
        const std::vector<InstalledWidgetPackageSnapshot>& values) const
    {
        std::vector<std::wstring> result;
        result.reserve(values.size());
        for (const auto& package : values)
        {
            if (MatchesFilter(package))
                result.push_back(package.packageId);
        }
        return result;
    }

    void PatchPackageRowState(
        const PackageRowBinding& binding,
        const InstalledWidgetPackageSnapshot& package)
    {
        const std::wstring packageState = PackageStateText(
            package, static_cast<bool>(binding.versionSelector));
        const std::wstring displayName = PackageDisplayName(package);
        binding.name.Text(displayName);
        const auto metadata = PackageMetadataText(package, packageState, binding.metadata);
        binding.metadata.Text(metadata);
        binding.metadata.Visibility(metadata.empty()
            ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        PopulatePackageDescription(binding.descriptionRow, package, binding.descriptionRefresh);
        binding.version.Text(
            L("app.settings.version", L"Version") + L": " +
            package.version);
        binding.version.Visibility(package.version.empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
        binding.author.Text(
            L("app.settings.author", L"Author") + L": " +
            package.author);
        binding.author.Visibility(package.author.empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
        if (binding.sourceId)
        {
            binding.sourceId.Text(
                L("app.settings.widgets_provider_id", L"Source ID") +
                L": " + package.sourceId);
            binding.sourceId.Visibility(package.sourceId.empty()
                    ? mux::Visibility::Collapsed
                    : mux::Visibility::Visible);
        }
        SetAutomation(binding.card, displayName, package.description);
        muxa::AutomationProperties::SetItemStatus(
            binding.card, packageState);
        for (const muxc::Button& action : binding.advancedActions)
            muxa::AutomationProperties::SetHelpText(
                action, package.description);

        if (binding.enabledAction)
        {
            const std::wstring label = L(package.enabled
                    ? "app.settings.widgets_disable"
                    : "app.settings.widgets_enable",
                package.enabled ? L"Disable" : L"Enable");
            binding.enabledAction.Content(winrt::box_value(label));
            SetAutomation(binding.enabledAction, label);
        }
        if (binding.addAction)
            binding.addAction.IsEnabled(package.canAddToDesktop);
        if (binding.versionSelector)
            binding.versionSelector.SelectedIndex(
                package.developmentOverrideActive ? 1 : 0);
    }

    [[nodiscard]] bool TryPatchInstalledRows(
        const std::vector<InstalledWidgetPackageSnapshot>& previousPackages,
        bool developerVisibilityChanged)
    {
        if (developerVisibilityChanged)
            return false;

        const std::vector<std::wstring> previousIds =
            VisiblePackageIds(previousPackages);
        const std::vector<std::wstring> currentIds =
            VisiblePackageIds(packages);
        if (previousIds != currentIds ||
            currentIds.size() != packageRowBindings.size())
        {
            return false;
        }
        std::vector<std::size_t> changedRows;
        for (std::size_t index = 0; index < currentIds.size(); ++index)
        {
            if (packageRowBindings[index].packageId != currentIds[index])
                return false;
            const auto previous = std::find_if(previousPackages.begin(),
                previousPackages.end(), [&](const auto& package) {
                    return package.packageId == currentIds[index];
                });
            const auto current = std::find_if(packages.begin(), packages.end(),
                [&](const auto& package) {
                    return package.packageId == currentIds[index];
                });
            if (previous == previousPackages.end() ||
                current == packages.end() ||
                (*previous != *current &&
                    !HasOnlyInlinePackageStateChanges(*previous, *current)))
            {
                return false;
            }
            if (*previous != *current)
                changedRows.push_back(index);
        }

        for (const std::size_t index : changedRows)
        {
            const auto current = std::find_if(packages.begin(), packages.end(),
                [&](const auto& package) {
                    return package.packageId == currentIds[index];
                });
            if (current != packages.end())
                PatchPackageRowState(packageRowBindings[index], *current);
        }
        return true;
    }

    void RenderInstalledRows()
    {
        RevokePackageRowEvents();
        installedRows.Children().Clear();
        packageRowBindings.clear();
        firstPackageTarget = nullptr;
        firstIncludedPackageTarget = nullptr;
        firstPermissionTarget = nullptr;

        bool anyPackage = false;
        for (const InstalledWidgetPackageSnapshot& package : packages)
        {
            if (!MatchesFilter(package))
                continue;
            anyPackage = true;
            AddPackageRow(package, installedRows);
        }
        if (!anyPackage)
        {
            installedRows.Children().Append(MakeSecondaryText(
                L("app.settings.widgets_filter_empty", L"No components")));
        }
        if (!permissionPackage.empty()) RevealPackagePermissions(permissionPackage);
    }

    mux::FrameworkElement RevealPackagePermissions(std::wstring_view packageId)
    {
        for (const auto& binding : packageRowBindings)
        {
            if (binding.packageId != packageId) continue;
            if (binding.permissions) binding.permissions.IsExpanded(true);
            return binding.permissionTarget ? binding.permissionTarget : binding.card;
        }
        return nullptr;
    }

    mux::FrameworkElement FocusPackagePermissions(std::wstring_view packageId)
    {
        if (closed || packageId.empty() || !FindPackage(std::wstring(packageId))) return nullptr;
        const bool hasRow = std::any_of(packageRowBindings.begin(), packageRowBindings.end(),
            [packageId](const auto& binding) { return binding.packageId == packageId; });
        const bool filtersChanged = filter != PackageFilter::All || !query.empty();
        const bool navigationChanged = permissionPackage != packageId ||
            filtersChanged;
        if (navigationChanged)
        {
            permissionPackage = packageId;
            filter = PackageFilter::All;
            query.clear();
            searchBox.Text(L"");
            RefreshFilterItems();
        }
        // Layout retries must keep the same element so it can finish loading.
        if (filtersChanged || !hasRow) RenderInstalledRows();
        return RevealPackagePermissions(packageId);
    }

    void UpdateManagementToolbarLayout()
    {
        const double width = managementToolbar.ActualWidth();
        if (width <= 0.0) return;
        // Preserve all three commands at ordinary sizes. At the supported
        // smaller window width they move together below a full-width search.
        const bool stacked = width < 744.0;
        managementToolbar.RowSpacing(stacked ? 8.0 : 0.0);
        managementToolbar.ColumnDefinitions().GetAt(1).Width(stacked
            ? mux::GridLength{0, mux::GridUnitType::Pixel}
            : mux::GridLengthHelper::Auto());
        muxc::Grid::SetColumnSpan(searchBox, stacked ? 2 : 1);
        searchBox.Width(stacked ? std::numeric_limits<double>::quiet_NaN() : 240.0);
        searchBox.HorizontalAlignment(stacked
            ? mux::HorizontalAlignment::Stretch : mux::HorizontalAlignment::Left);
        muxc::Grid::SetColumn(managementActions, stacked ? 0 : 1);
        muxc::Grid::SetColumnSpan(managementActions, stacked ? 2 : 1);
        muxc::Grid::SetRow(managementActions, stacked ? 1 : 0);
        managementActions.HorizontalAlignment(stacked
            ? mux::HorizontalAlignment::Stretch : mux::HorizontalAlignment::Right);
        for (std::uint32_t index = 0; index < managementActions.Children().Size(); ++index)
        {
            const auto button = managementActions.Children().GetAt(index).as<muxc::Control>();
            const bool visible = button.Visibility() == mux::Visibility::Visible;
            managementActions.ColumnDefinitions().GetAt(index).Width(!visible
                ? mux::GridLength{0, mux::GridUnitType::Pixel}
                : stacked ? mux::GridLength{1, mux::GridUnitType::Star}
                          : mux::GridLengthHelper::Auto());
            button.MaxWidth(stacked ? std::numeric_limits<double>::infinity() : 160.0);
        }
    }

    void RenderManagementControls()
    {
        installFileButton.IsEnabled(static_cast<bool>(actions.invoke));
        workshopButton.Visibility(workshopAvailable
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        workshopButton.IsEnabled(workshopAvailable &&
            static_cast<bool>(actions.invoke));
        selfDevelopButton.Visibility(actions.navigate
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        selfDevelopButton.IsEnabled(
            static_cast<bool>(actions.navigate));
        UpdateManagementToolbarLayout();
    }

    void RenderTask()
    {
        const bool searching = task.kind == WidgetsPageTaskKind::Searching;
        const bool running = task.kind != WidgetsPageTaskKind::None && !searching;
        searchStatusPanel.Visibility(searching ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        searchStatusRing.IsActive(searching);
        searchStatusText.Text(searching ? L("settings.widgets.searching", L"Searching…") : L"");
        taskPanel.Visibility(running
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        taskProgress.IsIndeterminate(running && !task.progress.has_value());
        if (task.progress)
            taskProgress.Value(std::clamp(*task.progress, 0.0, 1.0));
        const std::wstring status = task.status.empty()
            ? TaskText(task.kind)
            : task.status;
        taskStatus.Text(status);
        cancelTaskButton.Visibility(running && task.cancellable
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        cancelTaskButton.IsEnabled(running && task.cancellable);
        SetAutomation(taskProgress, status);
        SetAutomation(cancelTaskButton,
            L("settings.progress.cancel", L"Cancel"), status);
    }

    void RenderFeedback()
    {
        std::wstring title = feedback.title;
        if (!feedback.titleKey.empty())
            title = L(feedback.titleKey, title);
        const bool hasFeedback = feedback.severity !=
            WidgetsPageFeedbackSeverity::None &&
            (!title.empty() || !feedback.message.empty());
        const bool feedbackChanged = feedback != renderedFeedback;
        for (const muxc::InfoBar& bar : {
                 feedbackBar, developerFeedbackBar, debugFeedbackBar})
        {
            const bool showBar = hasFeedback &&
                (!feedback.managementOnly || bar == feedbackBar);
            bar.Severity(ToInfoBarSeverity(feedback.severity));
            bar.Title(title);
            bar.Message(feedback.message);
            if (!showBar || feedbackChanged)
                bar.IsOpen(showBar);
            SetAutomation(bar, title, feedback.message);
        }
        renderedFeedback = feedback;

        if (workshopSyncSeverity == WidgetsPageFeedbackSeverity::None)
        {
            workshopSyncBar.IsOpen(false);
            return;
        }
        const auto workshopTitle = L("app.settings.widgets_source_steam", L"Steam Workshop");
        std::wstring workshopMessage;
        if (workshopSyncSeverity == WidgetsPageFeedbackSeverity::Error)
            workshopMessage = L("app.settings.widgets_workshop_sync_read_failed",
                L"Steam's local Workshop cache could not be read. Installed components were kept.");
        else if (workshopSyncCacheIssue)
            workshopMessage = L("app.settings.widgets_workshop_sync_partial",
                L"Some local Workshop records could not be read. Readable entries still sync.");
        if (workshopSyncPackageIssue)
        {
            if (!workshopMessage.empty()) workshopMessage += L" ";
            workshopMessage += L("app.settings.widgets_workshop_sync_package_issues",
                L"Some component changes or subscription records could not be applied. Copy the logs for details.");
        }
        if (!workshopSyncAffectedItems.empty())
            workshopMessage += L" " + FormatValues(L("app.settings.widgets_workshop_sync_affected_items",
                L"Affected Workshop items: %s"), {workshopSyncAffectedItems});
        workshopSyncBar.Severity(ToInfoBarSeverity(workshopSyncSeverity));
        workshopSyncBar.Title(workshopTitle);
        workshopSyncBar.Message(workshopMessage);
        const auto copyLabel = L("app.settings.widgets_workshop_copy_logs", L"Copy logs");
        workshopCopyLogs.Content(winrt::box_value(copyLabel));
        workshopCopyLogs.Visibility(workshopSyncLog.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        SetAutomation(workshopCopyLogs, copyLabel);
        workshopSyncBar.IsOpen(true);
        SetAutomation(workshopSyncBar, workshopTitle, workshopMessage);
    }

    bool ApplySnapshot(const WidgetsPageSnapshot& snapshot)
    {
        if (closed || !active || snapshot.generation != generation)
            return false;
        if (hasRevision && snapshot.revision <= revision)
            return false;

        const std::vector<InstalledWidgetPackageSnapshot> previousPackages =
            packages;
        const bool previousDeveloperOverridesVisible =
            developerOverridesVisible;
        const std::wstring previousQuery = query;
        const PackageFilter previousFilter = filter;
        const bool firstPublication = !hasRevision;
        const bool workshopPresentationChanged = firstPublication ||
            workshopAvailable != snapshot.workshopAvailable;
        const bool installedPresentationChanged = firstPublication ||
            packages != snapshot.installed || developerOverridesVisible !=
                snapshot.developerOverridesVisible ||
            workshopPresentationChanged;
        const bool developerPresentationChanged =
            installedPresentationChanged ||
            agentSkills != snapshot.agentSkills ||
            agentSkillTargetMask != snapshot.agentSkillTargetMask ||
            agentSkillBasicEdition != snapshot.agentSkillBasicEdition ||
            agentSkillStatusError != snapshot.agentSkillStatusError ||
            developerActionStatus != snapshot.developerActionStatus ||
            developmentWorkspace != snapshot.developmentWorkspace ||
            componentCliPath != snapshot.componentCliPath ||
            developerPublisherAvailable !=
                snapshot.developerPublisherAvailable ||
            errors != snapshot.errors || diagnostics != snapshot.diagnostics;
        const bool controlPresentationChanged = firstPublication ||
            controlAgentSkills != snapshot.controlAgentSkills ||
            controlAgentSkillTargetMask != snapshot.controlAgentSkillTargetMask ||
            controlAgentSkillStatusError != snapshot.controlAgentSkillStatusError ||
            controlAgentSkillActionStatus != snapshot.controlAgentSkillActionStatus;
        const bool debugPresentationChanged =
            firstPublication || diagnostics != snapshot.diagnostics;
        updatingControls = true;
        revision = snapshot.revision;
        hasRevision = true;
        controlAgentSkills = snapshot.controlAgentSkills;
        controlAgentSkillTargetMask = snapshot.controlAgentSkillTargetMask;
        controlAgentSkillStatusError = snapshot.controlAgentSkillStatusError;
        controlAgentSkillActionStatus = snapshot.controlAgentSkillActionStatus;
        packages = snapshot.installed;
        agentSkills = snapshot.agentSkills;
        agentSkillTargetMask = snapshot.agentSkillTargetMask;
        agentSkillBasicEdition = snapshot.agentSkillBasicEdition;
        if (agentSkillEditionSelector.Items().Size() != 0)
            agentSkillEditionSelector.SelectedIndex(agentSkillBasicEdition ? 1 : 0);
        agentSkillStatusError = snapshot.agentSkillStatusError;
        developerActionStatus = snapshot.developerActionStatus;
        developmentWorkspace = snapshot.developmentWorkspace;
        componentCliPath = snapshot.componentCliPath;
        workshopAvailable = snapshot.workshopAvailable;
        developerPublisherAvailable =
            snapshot.developerPublisherAvailable;
        errors = snapshot.errors;
        diagnostics = snapshot.diagnostics;
        task = snapshot.task;
        feedback = snapshot.feedback;
        workshopSyncSeverity = snapshot.workshopSyncSeverity;
        workshopSyncAffectedItems = snapshot.workshopSyncAffectedItems;
        workshopSyncLog = snapshot.workshopSyncLog;
        workshopSyncCacheIssue = snapshot.workshopSyncCacheIssue;
        workshopSyncPackageIssue = snapshot.workshopSyncPackageIssue;
        developerOverridesVisible = snapshot.developerOverridesVisible;
        const bool acceptSearch =
            snapshot.searchRevision >= searchRevision &&
            snapshot.searchRevision >= requestedSearchRevision;
        const bool sourcePresentationChanged = acceptSearch &&
            (firstPublication || sources != snapshot.sources ||
                query != snapshot.searchQuery);
        if (acceptSearch)
        {
            searchRevision = snapshot.searchRevision;
            requestedSearchRevision = std::max(
                requestedSearchRevision, snapshot.searchRevision);
            sources = snapshot.sources;
            // Writing Text during composition can dismiss the IME candidates.
            if (!composingSearch && query != snapshot.searchQuery)
            {
                query = snapshot.searchQuery;
                searchBox.Text(query);
            }
        }
        const bool installedQueryChanged = previousQuery != query;
        if (installedPresentationChanged || installedQueryChanged)
        {
            if (installedPresentationChanged)
                RefreshFilterItems();
            const bool patched = !firstPublication &&
                !installedQueryChanged && previousFilter == filter &&
                TryPatchInstalledRows(previousPackages,
                    previousDeveloperOverridesVisible !=
                        developerOverridesVisible ||
                    workshopPresentationChanged);
            if (!patched)
                RenderInstalledRows();
        }
        if (developerPresentationChanged)
            RenderDeveloperRows();
        if (controlPresentationChanged)
            RenderAgentSkillRows(true);
        if (debugPresentationChanged)
            RenderDebugRows();
        if (installedPresentationChanged || sourcePresentationChanged)
            RenderManagementControls();
        RenderTask();
        RenderFeedback();
        updatingControls = false;
        return true;
    }

    void RefreshLocalizedText()
    {
        const bool previousUpdating = updatingControls;
        updatingControls = true;

        controlIntroTitle.Text(L("settings.agentOperations.introTitle",
            L"Organize your desktop with AI"));
        controlIntroDescription.Text(L("settings.agentOperations.description",
            L"Install the SnowDesktop Control Skill below, then ask your AI assistant to use widgets to organize desktop items, fine-tune visual effects, and adjust settings to fit the way you work."));
        agentAccessRow.SetText(
            L("settings.agentOperations.access", L"Allow agent access"),
            L("settings.agentOperations.access.description",
                L"Let local AI assistants read or change SnowDesktop through its control interface."));
        SetAutomation(agentAccessToggle, agentAccessRow.label.Text(), agentAccessRow.help.Text());
        agentInputBorderRow.SetText(
            L("settings.agentOperations.inputBorder", L"Show a border during automated input"),
            L("settings.agentOperations.inputBorder.description",
                L"Show a thin border around each screen while an agent controls the mouse or keyboard."));
        SetAutomation(agentInputBorderToggle, agentInputBorderRow.label.Text(), agentInputBorderRow.help.Text());
        controlSkillCard.title.Text(L("settings.agentOperations.skill", L"SnowDesktop Control Skill"));
        controlSkillCard.description.Text(L"");
        controlSkillCard.description.Visibility(mux::Visibility::Collapsed);
        controlSkillApplyButton.Content(winrt::box_value(L("app.settings.widgets_skill_sync_all", L"Apply Selection")));
        controlSkillRefreshButton.Content(winrt::box_value(L("app.settings.widgets_skill_check_updates", L"Check for Updates")));
        SetAutomation(controlSkillRefreshButton, L("app.settings.widgets_skill_check_updates", L"Check for Updates"));
        SetAutomation(controlSkillCard.root, controlSkillCard.title.Text(), controlSkillCard.description.Text());
        filterCard.title.Text(L("app.settings.widgets_my_components",
            L"My Components"));
        filterCard.description.Text(L"");
        filterCard.description.Visibility(mux::Visibility::Collapsed);
        developerOverridesCard.title.Text(L(
            "app.settings.widgets_agent_skill", L"Agent Skill"));
        developerOverridesCard.description.Text(L"");
        developerOverridesCard.description.Visibility(mux::Visibility::Collapsed);
        developerWorkspaceCard.title.Text(L(
            "app.settings.widgets_authoring_workspace",
            L"Development Workspace"));
        developerWorkspaceCard.description.Text(L"");
        developerWorkspaceCard.description.Visibility(mux::Visibility::Collapsed);
        developerCliCard.title.Text(L(
            "app.settings.widgets_component_cli", L"Component CLI"));
        developerCliCard.description.Text(L"");
        developerCliCard.description.Visibility(mux::Visibility::Collapsed);
        developerPublishCard.title.Text(L(
            "app.settings.widgets_authoring_publish", L"Publish"));
        developerPublishCard.description.Text(L"");
        developerPublishCard.description.Visibility(mux::Visibility::Collapsed);
        developerReferenceCard.title.Text(L(
            "app.settings.widgets_authoring_reference",
            L"Development Reference"));
        developerReferenceCard.description.Text(L"");
        developerReferenceCard.description.Visibility(mux::Visibility::Collapsed);
        iconReferenceTitle.Text(L(
            "app.settings.widgets_icon_reference", L"Icon Resources"));
        developerToolsCard.title.Text(L(
            "app.settings.widgets_runtime_diagnostics",
            L"Runtime Diagnostics"));
        developerToolsCard.description.Text(L"");
        developerToolsCard.description.Visibility(mux::Visibility::Collapsed);
        debugRuntimeCard.title.Text(L(
            "settings.debug.runtime", L"Runtime diagnostics"));
        debugRuntimeCard.description.Text(L"");
        debugRuntimeCard.description.Visibility(mux::Visibility::Collapsed);

        searchBox.PlaceholderText(L("app.settings.widgets_search_hint",
            L"Search components"));
        RefreshFilterItems();
        SetCenteredButtonText(installFileButton, L(
            "app.settings.widgets_install_package",
            L"Install from File..."));
        SetCenteredButtonText(workshopButton, L(
            "app.settings.widgets_open_steam_workshop",
            L"Open Workshop"));
        SetCenteredButtonText(selfDevelopButton, L(
            "app.settings.widgets_self_develop", L"Develop Your Own"));
        cancelTaskButton.Content(winrt::box_value(L(
            "settings.progress.cancel", L"Cancel")));
        developerRefreshButton.Content(winrt::box_value(L(
            "app.menu.refresh", L"Refresh")));
        const auto editionLabel = L("app.settings.widgets_skill_edition", L"Skill edition");
        SetAutomation(agentSkillEditionSelector, editionLabel);
        agentSkillEditionSelector.Items().Clear();
        agentSkillEditionSelector.Items().Append(winrt::box_value(AgentSkillEditionLabel(false)));
        agentSkillEditionSelector.Items().Append(winrt::box_value(AgentSkillEditionLabel(true)));
        agentSkillEditionSelector.SelectedIndex(agentSkillBasicEdition ? 1 : 0);
        agentSkillApplyButton.Content(winrt::box_value(L(
            "app.settings.widgets_skill_sync_all", L"Apply Selection")));
        agentSkillRefreshButton.Content(winrt::box_value(L(
            "app.settings.widgets_skill_check_updates",
            L"Check for Updates")));
        openDevelopmentFolderButton.Content(winrt::box_value(L(
            "app.settings.widgets_open_development_folder",
            L"Open Development Components Folder")));
        publishWorkspaceButton.Content(winrt::box_value(L(
            "app.settings.widgets_publish_steam", L"Publish to Steam")));
        copyAllErrorsButton.Content(winrt::box_value(L(
            "app.settings.copy_all", L"Copy All")));
        clearAllErrorsButton.Content(winrt::box_value(L(
            "app.settings.clear_all", L"Clear All")));
        copyDiagnosticsButton.Content(winrt::box_value(L(
            "app.settings.copy_diag", L"Copy Diagnostics")));
        debugRefreshButton.Content(winrt::box_value(L(
            "app.menu.refresh", L"Refresh")));

        const auto updateIconHeader = [this](const muxc::Expander& expander,
                                               std::string_view titleKey,
                                               std::wstring_view titleFallback,
                                               std::string_view hintKey,
                                               std::wstring_view hintFallback) {
            const auto header = expander.Header().try_as<muxc::StackPanel>();
            if (!header || header.Children().Size() < 2) return;
            if (const auto title = header.Children().GetAt(0).
                    try_as<muxc::TextBlock>())
                title.Text(L(titleKey, titleFallback));
            if (const auto hint = header.Children().GetAt(1).
                    try_as<muxc::TextBlock>())
                hint.Text(L(hintKey, hintFallback));
        };
        updateIconHeader(fluentIconsExpander,
            "app.settings.fluent_icons",
            L"Fluent System Icons Regular Characters",
            "app.settings.fluent_icon_hint",
            L"Click an icon to copy it. Set iconFont = \"fluent\" on the "
                L"Lua menu item that uses it.");
        updateIconHeader(fontAwesomeIconsExpander,
            "app.settings.fa_icons", L"Font Awesome Icon Characters",
            "app.settings.fa_icon_hint",
            L"Click an icon to copy its character, then paste it into a Lua "
                L"menu item's icon field.");

        SetAutomation(filterCard.root, filterCard.title.Text());
        SetAutomation(managementActions, filterCard.title.Text());
        SetAutomation(searchBox,
            L("app.settings.widgets_search", L"Search"),
            searchBox.PlaceholderText());
        SetAutomation(filterActions,
            L("app.settings.widgets_my_components", L"My Components"));
        SetAutomation(installFileButton,
            L("app.settings.widgets_install_package",
                L"Install from File..."));
        SetAutomation(workshopButton,
            L("app.settings.widgets_open_steam_workshop",
                L"Open Workshop"),
            L("app.settings.widgets_workshop_auto_sync_hint",
                 L"Manage Workshop subscriptions."));
        SetAutomation(selfDevelopButton,
            L("app.settings.widgets_self_develop", L"Develop Your Own"),
            L("app.settings.widgets_developer_tools",
                L"Component Developer Tools"));
        SetAutomation(developerOverridesCard.root,
            developerOverridesCard.title.Text(),
            developerOverridesCard.description.Text());
        SetAutomation(developerToolsCard.root,
            developerToolsCard.title.Text(),
            developerToolsCard.description.Text());
        SetAutomation(developerWorkspaceCard.root,
            developerWorkspaceCard.title.Text(),
            developerWorkspaceCard.description.Text());
        SetAutomation(developerCliCard.root,
            developerCliCard.title.Text(),
            developerCliCard.description.Text());
        SetAutomation(developerPublishCard.root,
            developerPublishCard.title.Text(),
            developerPublishCard.description.Text());
        SetAutomation(developerReferenceCard.root,
            developerReferenceCard.title.Text(),
            developerReferenceCard.description.Text());
        SetAutomation(agentSkillRefreshButton,
            L("app.settings.widgets_skill_check_updates",
                L"Check for Updates"),
            developerOverridesCard.description.Text());
        SetAutomation(openDevelopmentFolderButton,
            L("app.settings.widgets_open_development_folder",
                L"Open Development Components Folder"),
            developmentWorkspace);
        SetAutomation(publishWorkspaceButton,
            L("app.settings.widgets_publish_steam", L"Publish to Steam"),
            developerPublishCard.description.Text());
        SetAutomation(copyAllErrorsButton,
            L("app.settings.copy_all", L"Copy All"));
        SetAutomation(clearAllErrorsButton,
            L("app.settings.clear_all", L"Clear All"));
        SetAutomation(copyDiagnosticsButton,
            L("app.settings.copy_diag", L"Copy Diagnostics"));
        SetAutomation(debugRuntimeCard.root,
            debugRuntimeCard.title.Text(),
            debugRuntimeCard.description.Text());
        SetAutomation(developerRefreshButton,
            L("app.menu.refresh", L"Refresh"),
            developerToolsCard.description.Text());
        SetAutomation(debugRefreshButton,
            L("app.menu.refresh", L"Refresh"),
            debugRuntimeCard.description.Text());

        RenderInstalledRows();
        RenderAgentSkillRows(true);
        RenderDeveloperRows();
        RenderDebugRows();
        RenderTask();
        RenderFeedback();
        RenderManagementControls();
        updatingControls = previousUpdating;
    }

    mux::FrameworkElement FocusTarget(std::string_view focusId) const noexcept
    {
        if (focusId == "widgets.search")
            return searchBox;
        if (focusId == "widgets.install")
            return installFileButton;
        if (focusId == "widgets.workshop")
            return workshopButton;
        if (focusId == "widgets.developer")
            return selfDevelopButton;
        if (focusId == "widgets.sources")
            return workshopButton;
        if (focusId == "widgets.permissions")
            return firstPermissionTarget
                ? firstPermissionTarget
                : (firstPackageTarget ? firstPackageTarget : installedRows);
        if (focusId == "widgets.installed")
            return firstPackageTarget ? firstPackageTarget : installedRows;
        if (focusId == "widgets.included")
            return firstIncludedPackageTarget
                ? firstIncludedPackageTarget : installedRows;
        return nullptr;
    }

    mux::FrameworkElement DeveloperToolsFocusTarget(
        std::string_view focusId) const noexcept
    {
        if (focusId == "developer.overrides")
        {
            return firstDeveloperOverrideTarget
                ? firstDeveloperOverrideTarget
                : developerOverridesCard.root;
        }
        if (focusId == "developer.agentSkill")
            return firstDeveloperOverrideTarget
                ? firstDeveloperOverrideTarget
                : agentSkillApplyButton;
        if (focusId == "developer.workspace")
            return openDevelopmentFolderButton;
        if (focusId == "developer.cli")
            return developerCliCard.root;
        if (focusId == "developer.publish")
            return publishWorkspaceButton;
        if (focusId == "developer.reference")
            return fluentIconsExpander;
        if (focusId == "developer.runtime")
            return firstDeveloperDiagnosticTarget
                ? firstDeveloperDiagnosticTarget
                : copyDiagnosticsButton;
        if (focusId == "developer.tools")
        {
            return firstDeveloperDiagnosticTarget
                ? firstDeveloperDiagnosticTarget
                : copyDiagnosticsButton;
        }
        return nullptr;
    }

    mux::FrameworkElement DebugFocusTarget(
        std::string_view focusId) const noexcept
    {
        if (focusId == "debug.runtime")
        {
            return firstDebugDiagnosticTarget
                ? firstDebugDiagnosticTarget
                : debugRefreshButton;
        }
        return nullptr;
    }

    void Activate(std::uint64_t nextGeneration) noexcept
    {
        if (closed)
            return;
        active = true;
        if (generation != nextGeneration)
        {
            hasRevision = false;
            revision = 0;
            searchRevision = 0;
            requestedSearchRevision = 0;
        }
        generation = nextGeneration;
        callbackGate->generation.store(
            nextGeneration, std::memory_order_release);
        callbackGate->activation.fetch_add(1, std::memory_order_acq_rel);
        callbackGate->active.store(true, std::memory_order_release);
    }

    void Deactivate() noexcept
    {
        active = false;
        composingSearch = false;
        callbackGate->active.store(false, std::memory_order_release);
        callbackGate->activation.fetch_add(1, std::memory_order_acq_rel);
        diagnostics.clear();
        errors.clear();
        try
        {
            RenderDeveloperRows();
            RenderDebugRows();
        }
        catch (...)
        {
        }
    }

    void Close() noexcept
    {
        if (closed)
            return;
        closed = true;
        active = false;
        callbackGate->active.store(false, std::memory_order_release);
        callbackGate->closed.store(true, std::memory_order_release);

        RevokePackageRowEvents();
        Revoke(developerRevokers);
        Revoke(controlSkillRevokers);
        Revoke(debugRevokers);
        try
        {
            managementToolbar.SizeChanged(managementToolbarSizeToken);
            searchBox.TextChanged(searchChangedToken);
            workshopCopyLogs.Click(workshopCopyLogsToken);
            searchBox.TextCompositionStarted(searchCompositionStartedToken);
            searchBox.TextCompositionEnded(searchCompositionEndedToken);
            allFilterButton.Checked(allFilterToken);
            installedFilterButton.Checked(installedFilterToken);
            disabledFilterButton.Checked(disabledFilterToken);
            includedFilterButton.Checked(includedFilterToken);
            historicalFilterButton.Checked(historicalFilterToken);
            developmentFilterButton.Checked(developmentFilterToken);
            installFileButton.Click(installFileToken);
            workshopButton.Click(workshopToken);
            selfDevelopButton.Click(selfDevelopToken);
            cancelTaskButton.Click(cancelTaskToken);
            developerRefreshButton.Click(developerRefreshToken);
            agentAccessToggle.Toggled(agentAccessToken);
            agentInputBorderToggle.Toggled(agentInputBorderToken);
            controlSkillApplyButton.Click(controlSkillApplyToken);
            controlSkillRefreshButton.Click(controlSkillRefreshToken);
            agentSkillApplyButton.Click(agentSkillApplyToken);
            agentSkillRefreshButton.Click(agentSkillRefreshToken);
            agentSkillEditionSelector.SelectionChanged(agentSkillEditionToken);
            openDevelopmentFolderButton.Click(openDevelopmentFolderToken);
            publishWorkspaceButton.Click(publishWorkspaceToken);
            copyAllErrorsButton.Click(copyAllErrorsToken);
            clearAllErrorsButton.Click(clearAllErrorsToken);
            copyDiagnosticsButton.Click(copyDiagnosticsToken);
            fluentIconsGrid.ItemClick(fluentIconClickToken);
            fontAwesomeIconsGrid.ItemClick(fontAwesomeIconClickToken);
            fluentIconsGrid.ContainerContentChanging(
                fluentIconContainerToken);
            fontAwesomeIconsGrid.ContainerContentChanging(
                fontAwesomeIconContainerToken);
            debugRefreshButton.Click(debugRefreshToken);
        }
        catch (...)
        {
        }
        actions = {};
        packages.clear();
        agentSkills.clear();
        errors.clear();
        diagnostics.clear();
        sources.clear();
    }
};

WidgetsPagePresenter::WidgetsPagePresenter(
    LocalizeCallback localize,
    const mux::Style& cardStyle,
    const mux::DataTemplate& fluentGlyphTemplate,
    const mux::DataTemplate& fontAwesomeGlyphTemplate)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle,
          fluentGlyphTemplate, fontAwesomeGlyphTemplate))
{
}

WidgetsPagePresenter::~WidgetsPagePresenter()
{
    Close();
}

void WidgetsPagePresenter::SetActions(WidgetsPageActions actions)
{
    if (impl_ && !impl_->closed)
    {
        impl_->actions = std::move(actions);
        try
        {
            impl_->RenderManagementControls();
            impl_->RenderInstalledRows();
            impl_->RenderDeveloperRows();
        }
        catch (...)
        {
        }
    }
}

mux::UIElement WidgetsPagePresenter::Content() const noexcept
{
    return impl_ ? impl_->root : nullptr;
}

mux::UIElement WidgetsPagePresenter::DeveloperToolsContent() const noexcept
{
    return impl_ ? impl_->developerRoot : nullptr;
}

mux::UIElement WidgetsPagePresenter::AgentOperationsContent() const noexcept
{
    return impl_ ? impl_->controlRoot : nullptr;
}

mux::FrameworkElement WidgetsPagePresenter::AgentOperationsFocusTarget() const noexcept
{
    if (!impl_) return nullptr;
    return impl_->firstControlSkillTarget ? impl_->firstControlSkillTarget : impl_->controlSkillApplyButton;
}

void WidgetsPagePresenter::SetAgentActions(
    std::function<void(bool)> access, std::function<void(bool)> inputBorder)
{
    impl_->agentAccessChanged = std::move(access);
    impl_->agentInputBorderChanged = std::move(inputBorder);
}

void WidgetsPagePresenter::ApplyAgentSettings(bool enabled, bool showInputBorder)
{
    const bool wasUpdating = impl_->updatingControls;
    impl_->updatingControls = true;
    impl_->agentAccessToggle.IsOn(enabled);
    impl_->agentInputBorderToggle.IsOn(showInputBorder);
    impl_->updatingControls = wasUpdating;
}

mux::FrameworkElement WidgetsPagePresenter::AgentAccessFocusTarget() const noexcept
{
    return impl_ ? impl_->agentAccessToggle : nullptr;
}

mux::FrameworkElement WidgetsPagePresenter::AgentInputBorderFocusTarget() const noexcept
{
    return impl_ ? impl_->agentInputBorderToggle : nullptr;
}

mux::UIElement WidgetsPagePresenter::DebugContent() const noexcept
{
    return impl_ ? impl_->debugRoot : nullptr;
}

void WidgetsPagePresenter::Activate(std::uint64_t generation) noexcept
{
    if (impl_)
        impl_->Activate(generation);
}

void WidgetsPagePresenter::Deactivate() noexcept
{
    if (impl_)
        impl_->Deactivate();
}

bool WidgetsPagePresenter::ApplySnapshot(
    const WidgetsPageSnapshot& snapshot)
{
    return impl_ && impl_->ApplySnapshot(snapshot);
}

void WidgetsPagePresenter::RefreshLocalizedText()
{
    if (impl_ && !impl_->closed)
        impl_->RefreshLocalizedText();
}

mux::FrameworkElement WidgetsPagePresenter::FocusTarget(
    std::string_view focusId) const noexcept
{
    return impl_ ? impl_->FocusTarget(focusId) : nullptr;
}

mux::FrameworkElement WidgetsPagePresenter::FocusPackagePermissions(std::wstring_view packageId)
{
    return impl_ ? impl_->FocusPackagePermissions(packageId) : nullptr;
}

bool WidgetsPagePresenter::CanOpenPackagePermissions(std::wstring_view packageId) const noexcept
{
    if (!impl_ || impl_->closed || !impl_->active || !impl_->hasRevision ||
        !impl_->actions.editPermissions || !impl_->actions.invoke) return false;
    const auto* package = impl_->FindPackage(packageId);
    return package && package->valid && !package->permissions.empty();
}

void WidgetsPagePresenter::OpenPackagePermissions(std::wstring_view packageId)
{
    if (CanOpenPackagePermissions(packageId))
        impl_->OpenPermissionEditor(*impl_->FindPackage(packageId));
}

mux::FrameworkElement WidgetsPagePresenter::DeveloperToolsFocusTarget(
    std::string_view focusId) const noexcept
{
    return impl_ ? impl_->DeveloperToolsFocusTarget(focusId) : nullptr;
}

mux::FrameworkElement WidgetsPagePresenter::DebugFocusTarget(
    std::string_view focusId) const noexcept
{
    return impl_ ? impl_->DebugFocusTarget(focusId) : nullptr;
}

void WidgetsPagePresenter::Close() noexcept
{
    if (impl_)
        impl_->Close();
}

} // namespace snowdesktop::winui
