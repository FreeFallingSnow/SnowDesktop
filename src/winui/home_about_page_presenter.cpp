#include "pch.h"
#include "hotkey_recorder.h"
#include "common/l10n.h"
#include "settings/settings_snapshot.h"
#include "diagnostics/diagnostic_log_modules.h"
#include "diagnostics/diagnostic_retention.h"

#include "home_about_page_presenter.h"
#include "ui/input/touch_simulator.h"
#include "settings_presenter_controls.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <type_traits>
#include <optional>
#include <utility>
#include <vector>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace controls = presenter_controls;

namespace
{

struct Section
{
    muxc::Border root{nullptr};
    muxc::Border surface{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::TextBlock title{nullptr};
};

struct LinkEntry
{
    HomeAboutLink target = HomeAboutLink::SourceRepository;
    std::string labelKey;
    std::wstring fallback;
    muxc::HyperlinkButton button{nullptr};
    winrt::event_token clickToken{};
};

void InitializeSection(
    Section& section,
    const mux::Style& style,
    const muxc::StackPanel& page,
    bool paddedBody = true,
    const muxc::Button& headingAction = nullptr)
{
    section.root = muxc::Border{};
    section.root.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    section.content = muxc::StackPanel{};
    section.content.Spacing(9.0);
    section.content.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    section.title = muxc::TextBlock{};
    section.title.FontWeight(
        winrt::Windows::UI::Text::FontWeights::SemiBold());
    section.title.TextWrapping(mux::TextWrapping::Wrap);
    mux::FrameworkElement heading = section.title;
    if (headingAction)
    {
        controls::StyleSettingsSectionHeading(section.title);
        section.title.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::Grid header;
        header.ColumnSpacing(controls::kSettingControlGap);
        header.ColumnDefinitions().Append(muxc::ColumnDefinition{});
        muxc::ColumnDefinition actions;
        actions.Width(mux::GridLengthHelper::Auto());
        header.ColumnDefinitions().Append(actions);
        muxc::Grid::SetColumn(headingAction, 1);
        header.Children().Append(section.title);
        header.Children().Append(headingAction);
        heading = header;
    }
    section.surface = controls::InitializeSettingsGroup(
        section.root, heading, section.content, style, paddedBody);
    page.Children().Append(section.root);
}

muxc::Expander AppendDisclosure(const Section& section,
    const controls::SettingRow& header, const muxc::StackPanel& details)
{
    controls::UpdateSettingsSubrows(details);
    muxc::Expander disclosure;
    disclosure.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    disclosure.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
    disclosure.Padding({0.0});
    disclosure.Header(header.root);
    disclosure.Content(details);
    disclosure.IsExpanded(false);
    section.content.Children().Append(controls::SettingsDisclosureRow(
        disclosure, section.content.Children().Size() == 0));
    return disclosure;
}

muxc::TextBlock MakeBodyText(double opacity = 1.0)
{
    muxc::TextBlock text;
    text.TextWrapping(mux::TextWrapping::Wrap);
    text.Opacity(opacity);
    return text;
}

void SetAutomation(
    const mux::DependencyObject& object,
    std::wstring_view name,
    std::wstring_view help = {})
{
    muxa::AutomationProperties::SetName(object, std::wstring(name));
    muxa::AutomationProperties::SetHelpText(object, std::wstring(help));
}

} // namespace

struct HomeAboutPagePresenter::Impl
{
    explicit Impl(
        LocalizeCallback callback,
        const mux::Style& style,
        const mux::Style& navigationStyle)
        : localize(std::move(callback)), cardStyle(style),
          navigationCardStyle(navigationStyle)
    {
        BuildControls();
        HookEvents();
        RefreshLocalizedText();
        RenderStatus();
    }

    LocalizeCallback localize;
    HomeAboutPageActions actions;
    mux::Style cardStyle{nullptr};
    mux::Style navigationCardStyle{nullptr};
    muxc::StackPanel aboutRoot{nullptr};
    muxc::StackPanel debugRoot{nullptr};
    muxc::StackPanel logsRoot{nullptr};
    muxc::Expander credits{nullptr};
    muxc::HyperlinkButton fullNotices{nullptr};
    winrt::event_token fullNoticesToken{};

    Section introductionSection;
    Section authorSection;
    Section copyrightSection;
    Section profileSection;
    Section projectSection;
    Section communitySection;
    Section versionSection;
    Section thirdPartySection;
    Section dataSection;
    Section fontSection;
    Section referenceSection;
    muxc::TextBlock introductionText{nullptr};
    muxc::TextBlock authorText{nullptr};
    muxc::TextBlock copyrightText{nullptr};
    muxc::TextBlock licenseText{nullptr};
    std::vector<LinkEntry> links;

    controls::SettingRow versionRow;
    muxc::StackPanel versionControls{nullptr};
    muxc::Button versionButton{nullptr};
    muxc::Button checkUpdateButton{nullptr};

    struct LogEntry
    {
        snowdesktop::diagnostics::ModuleDescriptor descriptor;
        controls::SettingRow row;
        muxc::ToggleSwitch toggle{nullptr};
        winrt::event_token token{};
    };
    using FileAction = HomeAboutPageActions::FileAction;
    using Group = diagnostics::FileGroup;
    using Retention = diagnostics::Retention;
    struct FileRow
    {
        Group group;
        const char* key;
        const char* id;
        controls::SettingRow row;
        muxc::Button clear{nullptr};
        muxc::Button open{nullptr};
        muxc::Expander disclosure{nullptr};

        FileRow(Group kind, const char* title, const char* focus)
            : group(kind), key(title), id(focus) {}
    };
    struct Limit
    {
        const char* key;
        const char* id;
        int minimum;
        int maximum;
        controls::SettingRow row;
        muxc::NumberBox number{nullptr};
        Limit(const char* title, const char* focus, int low, int high)
            : key(title), id(focus), minimum(low), maximum(high) {}
    };
    Section fileSection;
    muxc::Expander moduleDisclosure{nullptr};
    FileRow runtimeFiles{Group::Runtime, L10N_KEY("settings.logs.manage.runtime"), "diagnostic-logs.runtime"};
    FileRow crashFiles{Group::CrashLog, L10N_KEY("settings.logs.manage.crash"), "diagnostic-logs.crash"};
    FileRow dumpFiles{Group::Dumps, L10N_KEY("settings.logs.manage.dumps"), "diagnostic-logs.dumps"};
    Limit rotation{L10N_KEY("settings.logs.manage.rotate"), "diagnostic-logs.rotate", 1, Retention::MaxLogMiB};
    Limit countLimit{L10N_KEY("settings.logs.manage.count"), "diagnostic-logs.count", 1, Retention::MaxCount};
    Limit sizeLimit{L10N_KEY("settings.logs.manage.size"), "diagnostic-logs.size", 1, Retention::MaxMiB};
    Limit dayLimit{L10N_KEY("settings.logs.manage.days"), "diagnostic-logs.days", 0, Retention::MaxDays};
    controls::SettingRow exportTextRow, exportDumpsRow, autoCleanupRow;
    muxc::Button exportText{nullptr}, exportDumps{nullptr}, refreshFiles{nullptr};
    muxc::Button resetDumps{nullptr}, resetLogs{nullptr};
    muxc::ToggleSwitch autoCleanup{nullptr};
    std::vector<std::function<void()>> fileRevokers;
    Retention retention;
    diagnostics::Inventory inventory;
    bool hasInventory = false;
    bool fileError = false;
    bool cleared = false;
    FileAction pendingAction = FileAction::Inspect;
    Section logSection;
    Section logExportSection;
    controls::SettingRow exportLogsRow;
    muxc::Button exportLogsButton{nullptr};
    muxc::InfoBar exportLogsInfo{nullptr};
    winrt::event_token exportLogsToken{};
    struct LogExportLifetime { Impl* owner; };
    std::shared_ptr<LogExportLifetime> logExportLifetime =
        std::make_shared<LogExportLifetime>(LogExportLifetime{this});
    bool logExportBusy = false;
    diagnostics::LogExportStatus logExportStatus = diagnostics::LogExportStatus::Cancelled;
    std::wstring exportedLogsPath;
    controls::SettingRow allLogsRow;
    muxc::ToggleSwitch allLogsToggle{nullptr};
    winrt::event_token allLogsToken{};
    std::vector<LogEntry> logEntries;
    std::uint32_t logModules = 0;
    Section debugProfileSection;
    controls::SettingRow profileRow;
    controls::SettingRow environmentRow;
    muxc::ComboBox environmentPicker{nullptr};
    muxc::CommandBar environmentCommands{nullptr};
    muxc::AppBarButton createEnvironmentButton{nullptr}, renameEnvironmentButton{nullptr};
    std::vector<settings::DebugEnvironmentSummary> environments;
    std::vector<std::pair<std::wstring, std::wstring>> renderedEnvironmentLabels;
    std::wstring environmentId;
    winrt::event_token environmentSelectionToken{}, createEnvironmentToken{}, renameEnvironmentToken{};
    controls::SettingRow desktopDirectoryRow;
    controls::SettingRow clearProfileRow;
    muxc::ToggleSwitch profileToggle{nullptr};
    muxc::TextBlock profileDataPath{nullptr};
    muxc::Button chooseDesktopButton{nullptr};
    muxc::Button clearProfileButton{nullptr};
    bool profileEnabled = false;
    std::wstring profileDirectory;
    std::wstring simulatedDesktop;
    winrt::event_token profileToken{}, chooseDesktopToken{}, clearProfileToken{};
    Section forceRestartSection;
    controls::SettingRow forceRestartToggleRow;
    controls::SettingRow forceRestartChordRow;
    muxc::ToggleSwitch forceRestartToggle{nullptr};
    HotkeyRecorder forceRestartRecorder;
    bool forceRestartEnabled = true;
    HotkeyChord forceRestartChord{MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN, 'S'};
    winrt::event_token forceRestartToken{};
    Section demoModeSection;
    Section initializationSection;
    Section animationSection;
    Section touchSimulationSection;
    controls::SettingRow touchSimulationRow;
    controls::SettingRow touchSimulationKeyRow;
    muxc::ToggleSwitch touchSimulationToggle{nullptr};
    HotkeyRecorder touchSimulationRecorder;
    winrt::event_token touchSimulationToken{};
    std::optional<bool> touchSimulationActive;
    bool touchSimulationEnabled = false;
    Section resetUnlockSection;
    Section crashSection;
    controls::SettingRow demoModeRow;
    muxc::ToggleSwitch demoModeToggle{nullptr};
    controls::SettingRow initializationRow;
    muxc::ToggleSwitch initializationToggle{nullptr};
    controls::SettingRow animationRow;
    muxc::ToggleSwitch animationToggle{nullptr};
    muxc::TextBlock animationStatus{nullptr};
    controls::SettingRow resetUnlockRow;
    muxc::Button resetUnlockButton{nullptr};
    muxc::Expander crashExpander{nullptr};
    muxc::StackPanel crashHeader{nullptr};
    muxc::TextBlock crashTitle{nullptr};
    muxc::TextBlock crashDescription{nullptr};
    muxc::Grid crashActionHost{nullptr};
    muxc::Button crashButton{nullptr};

    std::uint64_t generation = 0;
    std::uint64_t generalRevision = 0;
    std::uint64_t statusRevision = 0;
    bool hasSnapshot = false;
    bool hasStatusRevision = false;
    bool active = false;
    SettingsPage activePage = SettingsPage::Home;
    bool closed = false;
    bool updatingControls = false;
    bool demoModeEnabled = false;
    bool animationDiagnosticsEnabled = false;
    bool temporaryInitializationEnabled = false;
    bool debugUnlocked = false;
    unsigned versionClickCount = 0;

    std::wstring applicationVersion;
    bool packaged = false;
    std::wstring animationDiagnosticsStatus;

    winrt::event_token checkUpdateToken{};
    winrt::event_token versionClickToken{};
    winrt::event_token demoModeToken{};
    winrt::event_token initializationToken{};
    winrt::event_token animationToken{};
    winrt::event_token resetUnlockToken{};
    winrt::event_token crashToken{};

    [[nodiscard]] std::wstring L(
        std::string_view key,
        std::wstring_view fallback = {}) const
    {
        if (localize && !key.empty())
        {
            std::wstring value = localize(key);
            if (!value.empty())
                return value;
        }
        return std::wstring(fallback);
    }

    muxc::HyperlinkButton AddLink(
        const muxc::StackPanel& parent,
        HomeAboutLink target,
        std::string labelKey,
        std::wstring fallback)
    {
        LinkEntry entry;
        entry.target = target;
        entry.labelKey = std::move(labelKey);
        entry.fallback = std::move(fallback);
        entry.button = muxc::HyperlinkButton{};
        entry.button.HorizontalAlignment(mux::HorizontalAlignment::Left);
        entry.button.UseSystemFocusVisuals(true);
        parent.Children().Append(entry.button);
        links.push_back(std::move(entry));
        return links.back().button;
    }

    void AddAttribution(
        const Section& section,
        HomeAboutLink target,
        std::wstring label,
        std::wstring license,
        std::wstring copyright)
    {
        muxc::StackPanel group;
        group.Spacing(2.0);
        (void)AddLink(group, target, {}, std::move(label));
        auto attribution = MakeBodyText(0.68);
        attribution.Text(license + L" · " + copyright);
        attribution.Margin({12.0, 0.0, 0.0, 0.0});
        group.Children().Append(attribution);
        section.content.Children().Append(group);
    }

    void AddThirdPartyCredits()
    {
        // Mirror the project names, licenses and attribution in THIRD_PARTY_NOTICES.md.
        // Keep the full legal text and distribution scope in the notice document.
        using Link = HomeAboutLink;
        AddAttribution(thirdPartySection, Link::LibreHardwareMonitor, L"LibreHardwareMonitor", L"MPL-2.0",
            L"LibreHardwareMonitor contributors");
        AddAttribution(thirdPartySection, Link::IntelDptf, L"Intel Dynamic Platform and Thermal Framework",
            L"Apache-2.0", L"Copyright (c) 2013-2023 Intel Corporation");
        AddAttribution(thirdPartySection, Link::Html2Md, L"html2md", L"MIT", L"Copyright (c) 2022 Tim Gromeyer");
        AddAttribution(thirdPartySection, Link::Libical, L"libical", L"MPL-2.0", L"Eric Busboom and the libical contributors");
        AddAttribution(thirdPartySection, Link::Rive, L"Rive Native / Rive Runtime", L"MIT", L"Copyright (c) 2024, 2020 Rive");
        AddAttribution(thirdPartySection, Link::VisualCppRuntime, L"Microsoft Visual C++ Runtime", L"Microsoft Software License Terms", L"Microsoft Corporation");
        AddAttribution(thirdPartySection, Link::QrCodeGenerator, L"QR Code generator", L"MIT", L"Project Nayuki");
        AddAttribution(thirdPartySection, Link::WindowsAppSdk, L"Microsoft Windows App SDK",
            L"Microsoft Software License Terms", L"Copyright (c) Microsoft Corporation");
        AddAttribution(thirdPartySection, Link::WindowsMl, L"Microsoft Windows ML Runtime",
            L"Microsoft Software License Terms", L"Copyright (c) Microsoft Corporation");
        AddAttribution(thirdPartySection, Link::WebView2, L"Microsoft Edge WebView2 SDK",
            L"BSD 3-Clause", L"Copyright (c) Microsoft Corporation");
        AddAttribution(thirdPartySection, Link::CppWinRt, L"Microsoft.Windows.CppWinRT",
            L"MIT", L"Copyright (c) Microsoft Corporation");
        AddAttribution(thirdPartySection, Link::EverythingSdk, L"Everything SDK",
            L"MIT", L"Copyright (C) 2016, 2022 David Carpenter");
        AddAttribution(thirdPartySection, Link::DearImGui, L"Dear ImGui",
            L"MIT", L"Copyright (c) 2014-2025 Omar Cornut and contributors");
        AddAttribution(thirdPartySection, Link::Lua, L"Lua", L"MIT", L"Copyright (C) 1994-2024 Lua.org, PUC-Rio");
        AddAttribution(thirdPartySection, Link::Libwebp, L"libwebp", L"BSD 3-Clause", L"Copyright (c) 2010 Google Inc.");
        AddAttribution(thirdPartySection, Link::Puff, L"puff", L"zlib", L"Copyright (C) 2002-2013 Mark Adler, all rights reserved");
        AddAttribution(thirdPartySection, Link::MinHook, L"MinHook", L"BSD 2-Clause", L"Copyright (C) 2009-2017 Tsuda Kageyu");
        AddAttribution(thirdPartySection, Link::Perfetto, L"Perfetto SDK", L"Apache-2.0", L"The Android Open Source Project");
        AddAttribution(thirdPartySection, Link::SteamworksSdk, L"Steamworks SDK · SnowDesktop Steam Bridge",
            L"Steamworks SDK Access Agreement", L"Valve Corporation");
        AddAttribution(dataSection, Link::PinyinData, L"pinyin-data", L"MIT", L"Copyright (c) 2016 mozillazg");
        AddAttribution(dataSection, Link::WinUiAcrylicNoise, L"WinUI Acrylic Noise",
            L"MIT", L"Copyright (c) Microsoft Corporation. All rights reserved.");
        AddAttribution(fontSection, Link::FontAwesome, L"Font Awesome Free Solid",
            L"SIL Open Font License 1.1", L"Copyright (c) Font Awesome");
        AddAttribution(fontSection, Link::FluentSystemIcons, L"Fluent System Icons",
            L"MIT", L"Copyright (c) 2020 Microsoft Corporation");
        AddAttribution(fontSection, Link::MiSans, L"MiSans Regular", L"MiSans font intellectual property license",
            L"Copyright © 2020-2025 Beijing Xiaomi Mobile Software Co., Ltd.");
        AddAttribution(fontSection, Link::HarmonyOsSans, L"HarmonyOS Sans SC", L"HarmonyOS Sans Fonts License Agreement",
            L"Copyright 2021 Huawei Device Co., Ltd.");
        AddAttribution(referenceSection, Link::Yasb, L"YASB", L"MIT",
            L"Copyright (c) 2024 amnweb · Copyright (c) 2021 denBot");
        AddAttribution(referenceSection, Link::GraphicsEffect, L"OpenHarmony GraphicsEffect",
            L"Apache-2.0", L"Copyright (c) 2025-2026 Huawei Device Co., Ltd.");
        AddAttribution(referenceSection, Link::AttractionEffect, L"OpenHarmony RSAttractionEffectFilter",
            L"Apache-2.0", L"Copyright (c) 2024 Huawei Device Co., Ltd.");
        AddAttribution(referenceSection, Link::TranslucentTb, L"TranslucentTB", L"GPL-3.0-only", L"TranslucentTB contributors");
        AddAttribution(referenceSection, Link::DeskMakeover, L"DeskMakeover", L"MIT", L"Copyright (c) 2026 Jinming Yang");
        AddAttribution(referenceSection, Link::LiteMonitor, L"LiteMonitor", L"MIT", L"Diorser");
    }

    void BuildControls()
    {

        aboutRoot = muxc::StackPanel{};
        aboutRoot.Spacing(controls::kSettingsSectionSpacing);
        InitializeSection(introductionSection, cardStyle, aboutRoot);
        introductionText = MakeBodyText(0.78);
        introductionSection.content.Children().Append(introductionText);

        InitializeSection(authorSection, cardStyle, aboutRoot);
        authorText = MakeBodyText();
        authorText.Text(L"逍遥飘雪（郭云哲）"); // l10n-allow: fixed author name
        authorSection.content.Children().Append(authorText);

        InitializeSection(copyrightSection, cardStyle, aboutRoot);
        copyrightText = MakeBodyText(0.78);
        licenseText = MakeBodyText(0.78);
        copyrightSection.content.Children().Append(copyrightText);
        copyrightSection.content.Children().Append(licenseText);

        InitializeSection(profileSection, cardStyle, aboutRoot);
        (void)AddLink(profileSection.content,
            HomeAboutLink::Bilibili, {}, L"Bilibili");
        (void)AddLink(profileSection.content,
            HomeAboutLink::AuthorGitHub, {}, L"GitHub");
        (void)AddLink(profileSection.content,
            HomeAboutLink::Douyin, "app.settings.douyin", L"Douyin");
        (void)AddLink(profileSection.content,
            HomeAboutLink::Xiaohongshu,
            "app.settings.xiaohongshu", L"Xiaohongshu");

        InitializeSection(projectSection, cardStyle, aboutRoot);
        (void)AddLink(projectSection.content,
            HomeAboutLink::SourceRepository, {}, L"GitHub");
        (void)AddLink(projectSection.content,
            HomeAboutLink::OfficialWebsite,
            "settings.about.officialWebsite", L"Official website");

        InitializeSection(communitySection, cardStyle, aboutRoot);
        (void)AddLink(communitySection.content,
            HomeAboutLink::QqGroup,
            "app.settings.join_qq", L"Join QQ Group: 976422547");

        InitializeSection(versionSection, cardStyle, aboutRoot);
        versionControls = muxc::StackPanel{};
        versionControls.Spacing(7.0);
        versionControls.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        muxc::StackPanel versionActions;
        versionActions.Orientation(muxc::Orientation::Horizontal);
        versionActions.Spacing(8.0);
        versionActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        versionButton = muxc::Button{};
        versionButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        versionButton.VerticalAlignment(mux::VerticalAlignment::Center);
        versionButton.UseSystemFocusVisuals(true);
        checkUpdateButton = muxc::Button{};
        checkUpdateButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        checkUpdateButton.VerticalAlignment(mux::VerticalAlignment::Center);
        checkUpdateButton.UseSystemFocusVisuals(true);
        versionActions.Children().Append(versionButton);
        versionActions.Children().Append(checkUpdateButton);
        versionControls.Children().Append(versionActions);
        versionRow.Initialize(versionControls);
        versionSection.content.Children().Append(versionRow.root);

        InitializeSection(thirdPartySection, cardStyle, aboutRoot);
        InitializeSection(dataSection, cardStyle, aboutRoot);
        InitializeSection(fontSection, cardStyle, aboutRoot);
        InitializeSection(referenceSection, cardStyle, aboutRoot);
        AddThirdPartyCredits();

        // Version/update and support are the frequent About-page tasks.
        // Keep legal notices available in one explicitly named disclosure.
        aboutRoot.Children().Clear();
        for (const auto& section : {versionSection.root, introductionSection.root,
                 projectSection.root, communitySection.root, authorSection.root,
                 profileSection.root})
            aboutRoot.Children().Append(section);
        muxc::StackPanel lowerCards;
        lowerCards.Spacing(controls::kSettingsHeadingGap);
        lowerCards.Children().Append(copyrightSection.root);
        aboutRoot.Children().Append(lowerCards);
        muxc::StackPanel creditGroups;
        creditGroups.Spacing(24);
        fullNotices = muxc::HyperlinkButton{};
        fullNotices.HorizontalAlignment(mux::HorizontalAlignment::Left);
        fullNotices.UseSystemFocusVisuals(true);
        creditGroups.Children().Append(fullNotices);
        for (const auto* section : {&thirdPartySection, &dataSection,
                 &fontSection, &referenceSection})
        {
            section->surface.Padding({0, 0, 0, 0});
            section->surface.BorderThickness({0, 0, 0, 0});
            section->surface.Background(nullptr);
            creditGroups.Children().Append(section->root);
        }
        credits = muxc::Expander{};
        credits.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        credits.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        credits.IsExpanded(false);
        credits.Content(creditGroups);
        lowerCards.Children().Append(credits);
        debugRoot = muxc::StackPanel{};
        debugRoot.Spacing(controls::kSettingsHeadingGap);
        InitializeSection(forceRestartSection, cardStyle, debugRoot);
        forceRestartToggle = muxc::ToggleSwitch{};
        forceRestartToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        forceRestartToggleRow.Initialize(forceRestartToggle);
        forceRestartSection.content.Children().Append(forceRestartToggleRow.root);
        forceRestartRecorder.Root().HorizontalAlignment(mux::HorizontalAlignment::Right);
        forceRestartChordRow.Initialize(forceRestartRecorder.Root());
        forceRestartChordRow.SetCompactEditor();
        forceRestartChordRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        forceRestartSection.content.Children().Append(forceRestartChordRow.root);
        forceRestartRecorder.SetDefaultValue(
            {MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN, 'S'});

        InitializeSection(debugProfileSection, cardStyle, debugRoot);
        profileToggle = muxc::ToggleSwitch{};
        profileToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        profileToggle.UseSystemFocusVisuals(true);
        profileRow.Initialize(profileToggle, 180.0);
        environmentPicker = muxc::ComboBox{};
        environmentPicker.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        environmentRow.Initialize(environmentPicker);
        muxa::AutomationProperties::SetAutomationId(environmentPicker, L"debug.environment");
        environmentCommands = muxc::CommandBar{};
        environmentCommands.HorizontalAlignment(mux::HorizontalAlignment::Right);
        environmentCommands.DefaultLabelPosition(muxc::CommandBarDefaultLabelPosition::Right);
        environmentCommands.ClosedDisplayMode(muxc::AppBarClosedDisplayMode::Compact);
        environmentCommands.IsDynamicOverflowEnabled(true);
        createEnvironmentButton = muxc::AppBarButton{};
        createEnvironmentButton.Icon(muxc::SymbolIcon(muxc::Symbol::Add));
        renameEnvironmentButton = muxc::AppBarButton{};
        renameEnvironmentButton.Icon(muxc::SymbolIcon(muxc::Symbol::Edit));
        muxa::AutomationProperties::SetAutomationId(createEnvironmentButton, L"debug.environment.create");
        muxa::AutomationProperties::SetAutomationId(renameEnvironmentButton, L"debug.environment.rename");
        environmentCommands.PrimaryCommands().Append(createEnvironmentButton);
        environmentCommands.PrimaryCommands().Append(renameEnvironmentButton);
        profileDataPath = MakeBodyText(0.72);
        profileDataPath.IsTextSelectionEnabled(true);
        chooseDesktopButton = muxc::Button{};
        chooseDesktopButton.UseSystemFocusVisuals(true);
        desktopDirectoryRow.Initialize(chooseDesktopButton);
        clearProfileButton = muxc::Button{};
        clearProfileButton.UseSystemFocusVisuals(true);
        clearProfileRow.Initialize(clearProfileButton);
        debugProfileSection.content.Children().Append(profileRow.root);
        debugProfileSection.content.Children().Append(environmentRow.root);
        debugProfileSection.content.Children().Append(environmentCommands);
        debugProfileSection.content.Children().Append(profileDataPath);
        debugProfileSection.content.Children().Append(desktopDirectoryRow.root);
        debugProfileSection.content.Children().Append(clearProfileRow.root);

        logsRoot = muxc::StackPanel{};
        logsRoot.Spacing(controls::kSettingsSectionSpacing);
        InitializeSection(logExportSection, cardStyle, logsRoot, false);
        exportLogsButton = muxc::Button{};
        exportLogsButton.UseSystemFocusVisuals(true);
        exportLogsRow.Initialize(exportLogsButton);
        logExportSection.content.Children().Append(exportLogsRow.root);
        exportLogsInfo = muxc::InfoBar{};
        presenter_controls::BindInfoBarVisibility(exportLogsInfo);
        exportLogsInfo.IsClosable(false);
        logsRoot.Children().Append(exportLogsInfo);
        BuildFileControls();
        controls::UpdateSettingsSubrows(logExportSection.content, 0.0);

        InitializeSection(logSection, cardStyle, logsRoot, false);
        muxc::StackPanel modules;
        allLogsToggle = muxc::ToggleSwitch{};
        allLogsToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        allLogsToggle.UseSystemFocusVisuals(true);
        allLogsRow.Initialize(allLogsToggle, 180.0);
        logEntries.reserve(snowdesktop::diagnostics::LogModules.size());
        for (const auto& descriptor : snowdesktop::diagnostics::LogModules)
        {
            LogEntry entry;
            entry.descriptor = descriptor;
            entry.toggle = muxc::ToggleSwitch{};
            entry.toggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
            entry.toggle.UseSystemFocusVisuals(true);
            entry.row.Initialize(entry.toggle, 180.0);
            modules.Children().Append(entry.row.root);
            logEntries.push_back(std::move(entry));
        }
        moduleDisclosure = AppendDisclosure(logSection, allLogsRow, modules);

        InitializeSection(demoModeSection, cardStyle, debugRoot);
        demoModeSection.title.Visibility(mux::Visibility::Collapsed);
        demoModeToggle = muxc::ToggleSwitch{};
        demoModeToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        demoModeToggle.UseSystemFocusVisuals(true);
        demoModeRow.Initialize(demoModeToggle, 180.0);
        demoModeSection.content.Children().Append(demoModeRow.root);

        InitializeSection(initializationSection, cardStyle, debugRoot);
        initializationSection.title.Visibility(mux::Visibility::Collapsed);
        initializationToggle = muxc::ToggleSwitch{};
        initializationToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        initializationToggle.UseSystemFocusVisuals(true);
        initializationRow.Initialize(initializationToggle, 180.0);
        initializationSection.content.Children().Append(initializationRow.root);

        InitializeSection(animationSection, cardStyle, debugRoot);
        animationSection.title.Visibility(mux::Visibility::Collapsed);
        animationToggle = muxc::ToggleSwitch{};
        animationToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        animationToggle.UseSystemFocusVisuals(true);
        animationStatus = MakeBodyText(0.72);
        animationStatus.Visibility(mux::Visibility::Collapsed);
        animationRow.Initialize(animationToggle);
        animationRow.text.Children().Append(animationStatus);
        animationSection.content.Children().Append(animationRow.root);

        InitializeSection(touchSimulationSection, cardStyle, debugRoot, false);
        touchSimulationSection.title.Visibility(mux::Visibility::Collapsed);
        touchSimulationToggle = muxc::ToggleSwitch{};
        touchSimulationToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        touchSimulationToggle.UseSystemFocusVisuals(true);
        touchSimulationRow.Initialize(touchSimulationToggle);
        touchSimulationSection.content.Children().Append(touchSimulationRow.root);
        touchSimulationRecorder.SetHeldBindingMode(true);
        touchSimulationRecorder.SetDefaultValue({0, touch_simulation::DefaultKey});
        touchSimulationRecorder.Root().HorizontalAlignment(mux::HorizontalAlignment::Right);
        touchSimulationKeyRow.Initialize(touchSimulationRecorder.Root());
        touchSimulationKeyRow.SetCompactEditor();
        touchSimulationKeyRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        touchSimulationSection.content.Children().Append(touchSimulationKeyRow.root);
        presenter_controls::UpdateSettingsSubrows(touchSimulationSection.content, 0.0);

        InitializeSection(resetUnlockSection, cardStyle, debugRoot);
        resetUnlockSection.title.Visibility(mux::Visibility::Collapsed);
        resetUnlockButton = muxc::Button{};
        resetUnlockButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        resetUnlockButton.UseSystemFocusVisuals(true);
        resetUnlockRow.Initialize(resetUnlockButton);
        resetUnlockSection.content.Children().Append(resetUnlockRow.root);

        InitializeSection(crashSection, cardStyle, debugRoot);
        crashSection.title.Visibility(mux::Visibility::Collapsed);
        crashExpander = muxc::Expander{};
        crashExpander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        crashExpander.HorizontalContentAlignment(
            mux::HorizontalAlignment::Stretch);
        crashExpander.IsExpanded(false);
        crashHeader = muxc::StackPanel{};
        crashHeader.Spacing(3.0);
        crashTitle = MakeBodyText();
        crashTitle.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        crashDescription = MakeBodyText(0.68);
        crashHeader.Children().Append(crashTitle);
        crashHeader.Children().Append(crashDescription);
        crashExpander.Header(crashHeader);
        crashActionHost = muxc::Grid{};
        crashButton = muxc::Button{};
        crashButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        crashButton.UseSystemFocusVisuals(true);
        crashActionHost.Children().Append(crashButton);
        crashExpander.Content(crashActionHost);
        crashSection.root.Child(crashExpander);
    }

    void HookEvents()
    {
        fullNoticesToken = fullNotices.Click([this](const auto&, const auto&) {
            Invoke(HomeAboutCommand::OpenThirdPartyNotices);
        });
        for (LinkEntry& link : links)
        {
            const HomeAboutLink target = link.target;
            link.clickToken = link.button.Click(
                [this, target](const auto&, const auto&) {
                    if (CanInvokeAbout() && actions.openLink)
                        actions.openLink(generation, target);
                });
        }

        checkUpdateToken = checkUpdateButton.Click(
            [this](const auto&, const auto&) {
                if (packaged)
                    Invoke(HomeAboutCommand::CheckForUpdates);
            });
        versionClickToken = versionButton.Click(
            [this](const auto&, const auto&) {
                if (!CanInvokeAbout() || debugUnlocked)
                    return;
                ++versionClickCount;
                if (versionClickCount < 5 || !actions.unlockDebug)
                    return;
                if (!actions.unlockDebug(generation))
                    return;
                debugUnlocked = true;
                if (actions.navigate)
                {
                    actions.navigate(
                        SettingsRoute::ForPage(SettingsPage::Debug));
                }
            });
        exportLogsToken = exportLogsButton.Click([this](const auto&, const auto&) {
            RunFileAction(FileAction::Export, Group::All);
        });
        allLogsToken = allLogsToggle.Toggled([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeLogs() || !actions.updateGeneral) return;
            const bool enabled = allLogsToggle.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [enabled](GeneralSettings& settings) {
                    settings.diagnosticLogModules = enabled
                        ? snowdesktop::diagnostics::AllLogModules : 0u;
                });
        });
        for (auto& entry : logEntries)
        {
            const auto module = entry.descriptor.module;
            const auto toggle = entry.toggle;
            entry.token = toggle.Toggled([this, module, toggle](const auto&, const auto&) {
                if (updatingControls || !CanInvokeLogs() || !actions.updateGeneral) return;
                const bool enabled = toggle.IsOn();
                actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                    [module, enabled](GeneralSettings& settings) {
                        const auto bit = snowdesktop::diagnostics::ModuleBit(module);
                        if (enabled) settings.diagnosticLogModules |= bit;
                        else settings.diagnosticLogModules &= ~bit;
                    });
            });
        }
        profileToken = profileToggle.Toggled([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeDebug() || !actions.setDebugProfileEnabled) return;
            actions.setDebugProfileEnabled(generation, profileToggle.IsOn());
            RenderStatus();
        });
        environmentSelectionToken = environmentPicker.SelectionChanged([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeDebug() || !actions.selectDebugEnvironment) return;
            const auto selected = environmentPicker.SelectedIndex();
            if (selected >= 0 && static_cast<std::size_t>(selected) < environments.size() &&
                environments[static_cast<std::size_t>(selected)].id != environmentId)
            {
                actions.selectDebugEnvironment(generation, environments[static_cast<std::size_t>(selected)].id);
                RenderStatus();
            }
        });
        createEnvironmentToken = createEnvironmentButton.Click([this](const auto&, const auto&) {
            if (CanInvokeDebug() && actions.createDebugEnvironment) actions.createDebugEnvironment(generation);
        });
        renameEnvironmentToken = renameEnvironmentButton.Click([this](const auto&, const auto&) {
            if (CanInvokeDebug() && actions.renameDebugEnvironment) actions.renameDebugEnvironment(generation);
        });
        chooseDesktopToken = chooseDesktopButton.Click([this](const auto&, const auto&) {
            if (CanInvokeDebug() && actions.chooseDebugDesktop) actions.chooseDebugDesktop(generation);
        });
        clearProfileToken = clearProfileButton.Click([this](const auto&, const auto&) {
            if (CanInvokeDebug() && actions.clearDebugProfile) actions.clearDebugProfile(generation);
        });
        forceRestartToken = forceRestartToggle.Toggled([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeDebug() || !actions.updateGeneral) return;
            const bool enabled = forceRestartToggle.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [enabled](GeneralSettings& settings) { settings.forceRestartHotkeyEnabled = enabled; });
        });
        forceRestartRecorder.SetAvailabilityProbe([this](HotkeyChord chord,
            std::uint64_t expectedGeneration, std::uint64_t requestId,
            HotkeyRecorder::AvailabilityCompletion completion) {
            if (closed || !hasSnapshot || expectedGeneration != generation || !actions.probeHotkey)
            {
                completion(false, L("app.settings.hotkey_conflict_system"));
                return;
            }
            actions.probeHotkey(SettingsHostActions::HotkeyTarget::ForceRestart,
                chord, expectedGeneration, requestId, std::move(completion));
        });
        forceRestartRecorder.SetCommittedCallback([this](HotkeyChord chord) {
            if (!CanInvokeDebug() || !actions.updateGeneral) return;
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [chord](GeneralSettings& settings) {
                    settings.forceRestartHotkeyModifiers = chord.modifiers;
                    settings.forceRestartHotkeyVirtualKey = chord.virtualKey;
                });
        });
        demoModeToken = demoModeToggle.Toggled(
            [this](const auto&, const auto&) {
                if (updatingControls || !CanInvokeDebug() ||
                    !actions.updateGeneral)
                {
                    return;
                }
                const bool enabled = demoModeToggle.IsOn();
                actions.updateGeneral(generation,
                    SettingsUpdateMode::PreviewAndCommit,
                    [enabled](GeneralSettings& settings) {
                        settings.demoModeEnabled = enabled;
                    });
            });
        initializationToken = initializationToggle.Toggled(
            [this](const auto&, const auto&) {
                if (updatingControls || !CanInvokeDebug() || !actions.setTemporaryInitialization)
                    return;
                actions.setTemporaryInitialization(generation, initializationToggle.IsOn());
                RenderStatus();
            });
        animationToken = animationToggle.Toggled(
            [this](const auto&, const auto&) {
                if (updatingControls || !CanInvokeDebug() ||
                    !actions.setAnimationDiagnostics)
                {
                    return;
                }
                actions.setAnimationDiagnostics(
                    generation, animationToggle.IsOn());
            });
        touchSimulationToken = touchSimulationToggle.Toggled([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeDebug() || !actions.updateGeneral) return;
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [enabled = touchSimulationToggle.IsOn()](GeneralSettings& settings) {
                    settings.touchSimulationEnabled = enabled && settings.touchSimulationKey != 0;
                });
        });
        touchSimulationRecorder.SetAvailabilityProbe([](HotkeyChord chord, std::uint64_t,
            std::uint64_t, HotkeyRecorder::AvailabilityCompletion completion) {
            completion(touch_simulation::ValidBinding(chord.modifiers, chord.virtualKey), {});
        });
        touchSimulationRecorder.SetCommittedCallback([this](HotkeyChord chord) {
            if (!CanInvokeDebug() || !actions.updateGeneral) return;
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [chord](GeneralSettings& settings) {
                    settings.touchSimulationModifiers = chord.modifiers;
                    settings.touchSimulationKey = chord.virtualKey;
                    if (chord.Empty()) settings.touchSimulationEnabled = false;
                });
        });
        resetUnlockToken = resetUnlockButton.Click(
            [this](const auto&, const auto&) {
                if (CanInvokeDebug() && actions.requestResetUnlockConfirmation)
                    actions.requestResetUnlockConfirmation(generation);
            });
        crashToken = crashButton.Click(
            [this](const auto&, const auto&) {
                if (CanInvokeDebug() &&
                    actions.requestCrashTestConfirmation)
                {
                    actions.requestCrashTestConfirmation(generation);
                }
            });
    }

    [[nodiscard]] bool CanInvoke() const noexcept
    {
        return !closed && active && hasSnapshot;
    }

    [[nodiscard]] bool CanInvokeAbout() const noexcept
    {
        return CanInvoke() && activePage == SettingsPage::About;
    }

    [[nodiscard]] bool CanInvokeDebug() const noexcept
    {
        return CanInvoke() && activePage == SettingsPage::Debug;
    }

    [[nodiscard]] bool CanInvokeLogs() const noexcept
    {
        return CanInvoke() && activePage == SettingsPage::DiagnosticLogs;
    }

    static muxc::StackPanel ActionPanel()
    {
        muxc::StackPanel panel;
        panel.Orientation(muxc::Orientation::Horizontal);
        panel.Spacing(8);
        panel.HorizontalAlignment(mux::HorizontalAlignment::Right);
        return panel;
    }

    void BuildFileControls()
    {
        const auto append = [](const muxc::StackPanel& rows, controls::SettingRow& row,
            const mux::UIElement& editor) {
            row.Initialize(editor);
            row.SetControlAlignment(mux::HorizontalAlignment::Right);
            rows.Children().Append(row.root);
        };
        const auto wire = [this](const muxc::Button& button, auto action) {
            const auto token = button.Click([action](const auto&, const auto&) { action(); });
            fileRevokers.emplace_back([button, token] { button.Click(token); });
        };
        const auto fileButton = [this, &wire](muxc::Button& button, FileAction action, Group group) {
            button = muxc::Button{};
            wire(button, [this, action, group] { RunFileAction(action, group); });
        };
        fileButton(exportText, FileAction::Export, Group::Logs);
        fileButton(exportDumps, FileAction::Export, Group::Dumps);
        fileButton(refreshFiles, FileAction::Inspect, Group::All);
        append(logExportSection.content, exportTextRow, exportText);
        append(logExportSection.content, exportDumpsRow, exportDumps);

        InitializeSection(fileSection, cardStyle, logsRoot, false, refreshFiles);
        muxc::StackPanel logOptions, dumpOptions;
        resetDumps = muxc::Button{};
        resetLogs = muxc::Button{};
        autoCleanup = muxc::ToggleSwitch{};
        autoCleanup.MinWidth(0);
        auto cleanupActions = ActionPanel();
        cleanupActions.Children().Append(resetDumps);
        cleanupActions.Children().Append(autoCleanup);
        append(dumpOptions, autoCleanupRow, cleanupActions);
        const auto toggleToken = autoCleanup.Toggled([this](const auto&, const auto&) {
            if (updatingControls || !CanInvokeLogs() || !actions.updateGeneral) return;
            actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                [on = autoCleanup.IsOn()](GeneralSettings& settings) {
                    settings.diagnosticRetention.automatic = on;
                });
        });
        fileRevokers.emplace_back([this, toggleToken] { autoCleanup.Toggled(toggleToken); });

        for (auto* reset : {&resetDumps, &resetLogs})
        {
            wire(*reset, [this, dumps = reset == &resetDumps] {
                if (!CanInvokeLogs() || !actions.updateGeneral) return;
                actions.updateGeneral(generation, SettingsUpdateMode::Commit, [dumps](GeneralSettings& settings) {
                    auto& value = settings.diagnosticRetention;
                    if (dumps)
                    {
                        const auto log = value.logMiB;
                        value = {};
                        value.logMiB = log;
                    }
                    else value.logMiB = Retention{}.logMiB;
                });
            });
        }
        const auto limit = [this, &append](const muxc::StackPanel& rows,
            Limit& item, auto field, const muxc::Button& reset = nullptr) {
            item.number = muxc::NumberBox{};
            item.number.Minimum(item.minimum);
            item.number.Maximum(item.maximum);
            item.number.SmallChange(1);
            item.number.Width(112);
            item.number.SpinButtonPlacementMode(muxc::NumberBoxSpinButtonPlacementMode::Compact);
            auto panel = ActionPanel();
            if (reset) panel.Children().Append(reset);
            panel.Children().Append(item.number);
            append(rows, item.row, panel);
            const auto token = item.number.ValueChanged([this, field, control = item.number](const auto&, const auto&) {
                if (updatingControls || !CanInvokeLogs() || !actions.updateGeneral) return;
                const double raw = control.Value();
                const double value = std::isfinite(raw)
                    ? std::clamp(std::round(raw), control.Minimum(), control.Maximum())
                    : static_cast<double>(retention.*field);
                if (raw != value)
                {
                    updatingControls = true;
                    control.Value(value);
                    updatingControls = false;
                }
                if (value == retention.*field) return;
                actions.updateGeneral(generation, SettingsUpdateMode::Commit,
                    [field, value](GeneralSettings& settings) {
                        auto& target = settings.diagnosticRetention.*field;
                        target = static_cast<std::remove_reference_t<decltype(target)>>(value);
                    });
            });
            fileRevokers.emplace_back([control = item.number, token] { control.ValueChanged(token); });
        };
        limit(logOptions, rotation, &Retention::logMiB, resetLogs);
        limit(dumpOptions, countLimit, &Retention::dumpCount);
        limit(dumpOptions, sizeLimit, &Retention::dumpMiB);
        limit(dumpOptions, dayLimit, &Retention::dumpDays);

        for (auto* item : {&runtimeFiles, &crashFiles, &dumpFiles})
        {
            fileButton(item->clear, FileAction::Clear, item->group);
            if (item->group == Group::CrashLog)
            {
                append(fileSection.content, item->row, item->clear);
                continue;
            }
            auto panel = ActionPanel();
            fileButton(item->open, FileAction::Open, item->group);
            panel.Children().Append(item->open);
            panel.Children().Append(item->clear);
            item->row.Initialize(panel, 0.0);
            item->row.SetControlAlignment(mux::HorizontalAlignment::Right);
            item->disclosure = AppendDisclosure(fileSection, item->row,
                item->group == Group::Runtime ? logOptions : dumpOptions);
        }
        controls::UpdateSettingsSubrows(fileSection.content, 0.0);
    }

    void RunFileAction(FileAction action, Group group)
    {
        if (!CanInvokeLogs() || logExportBusy || !actions.manageFiles) return;
        logExportBusy = true;
        pendingAction = action;
        fileError = cleared = false;
        logExportStatus = diagnostics::LogExportStatus::Cancelled;
        exportedLogsPath.clear();
        RenderLogExport();
        const std::weak_ptr<LogExportLifetime> weak = logExportLifetime;
        actions.manageFiles(generation, action, group,
            [weak, action, expected = generation](HomeAboutPageActions::FileResult result) {
                const auto lifetime = weak.lock();
                if (!lifetime || lifetime->owner->generation != expected) return;
                auto& self = *lifetime->owner;
                self.logExportBusy = false;
                self.logExportStatus = result.status;
                self.exportedLogsPath = std::move(result.path);
                self.fileError = !result.success;
                self.cleared = action == FileAction::Clear && result.success && result.scanned;
                if (result.scanned)
                {
                    self.inventory = std::move(result.inventory);
                    self.hasInventory = true;
                }
                self.RenderLogExport();
            });
    }

    std::wstring Usage(Group group) const
    {
        if (!hasInventory) return L"—";
        std::uintmax_t bytes = 0;
        std::size_t count = 0;
        for (const auto& file : inventory.files)
        {
            if (group != file.group) continue;
            bytes += file.bytes;
            ++count;
        }
        wchar_t size[64]{};
        if (bytes < 1024) swprintf_s(size, L"%llu B", static_cast<unsigned long long>(bytes));
        else if (bytes < 1024 * 1024) swprintf_s(size, L"%.1f KiB", static_cast<double>(bytes) / 1024);
        else swprintf_s(size, L"%.2f MiB", static_cast<double>(bytes) / (1024 * 1024));
        return L("settings.logs.manage.files") + L" " + std::to_wstring(count) + L"  ·  " + size;
    }

    void RenderFileRows()
    {
        const bool ready = !logExportBusy && static_cast<bool>(actions.manageFiles);
        const auto button = [this, ready](const muxc::Button& control, const char* key,
            const std::wstring& context, std::string id) {
            const auto text = L(key);
            control.Content(winrt::box_value(text));
            control.IsEnabled(ready);
            SetAutomation(control, context + L" " + text);
            muxa::AutomationProperties::SetAutomationId(control, winrt::to_hstring(id));
        };
        exportLogsButton.IsEnabled(ready);
        exportTextRow.SetText(L("settings.logs.manage.logs"),
            L("settings.logs.manage.runtime") + L" · " + L("settings.logs.manage.crash"));
        exportDumpsRow.SetText(L("settings.logs.manage.exportDumps"), L"*.dmp");
        button(exportText, "settings.logs.export.button", L("settings.logs.manage.logs"), "diagnostic-logs.exportText");
        button(exportDumps, "settings.logs.export.button", L("settings.logs.manage.exportDumps"), "diagnostic-logs.exportDumps");
        button(refreshFiles, "app.menu.refresh", L("settings.logs.manage.title"), "diagnostic-logs.refresh");
        for (auto* item : {&runtimeFiles, &crashFiles, &dumpFiles})
        {
            const auto title = L(item->key);
            const auto usage = Usage(item->group);
            item->row.SetText(title, usage);
            if (item->disclosure) SetAutomation(item->disclosure, title, usage);
            button(item->clear, "settings.logs.manage.clear", title, item->id);
            item->clear.IsEnabled(ready && std::ranges::any_of(inventory.files,
                [item](const auto& file) { return file.group == item->group; }));
            if (item->open) button(item->open, "app.interact.open_folder", title, std::string(item->id) + ".open");
        }
    }

    void RenderLogExport()
    {
        using Status = diagnostics::LogExportStatus;
        using Severity = muxc::InfoBarSeverity;
        RenderFileRows();
        std::string_view key;
        auto severity = Severity::Informational;
        if (logExportBusy)
        {
            if (pendingAction == FileAction::Export) key = "settings.logs.export.busy";
        }
        else if (fileError || (pendingAction == FileAction::Inspect && inventory.incomplete))
        {
            key = "settings.logs.manage.failed";
            severity = Severity::Warning;
        }
        else if (cleared)
        {
            key = "settings.logs.manage.done";
            severity = Severity::Success;
        }
        else
        {
            switch (logExportStatus)
            {
            case Status::Cancelled: break;
            case Status::Saved: key = "settings.logs.export.saved"; severity = Severity::Success; break;
            case Status::Partial: key = "settings.logs.export.partial"; severity = Severity::Warning; break;
            case Status::Empty: key = "settings.logs.export.empty"; break;
            case Status::Failed: key = "settings.logs.export.failed"; severity = Severity::Error; break;
            }
        }
        auto message = L(key);
        if (!logExportBusy && !exportedLogsPath.empty())
            message += L"\n" + exportedLogsPath;
        exportLogsInfo.Severity(severity);
        exportLogsInfo.Message(message);
        exportLogsInfo.IsOpen(!key.empty());
    }

    void Invoke(HomeAboutCommand command)
    {
        if (CanInvokeAbout() && actions.invoke)
            actions.invoke(generation, command);
    }

    void SetButtonText(
        const muxc::Button& button,
        std::string_view key,
        std::wstring_view fallback)
    {
        const std::wstring text = L(key, fallback);
        button.Content(winrt::box_value(text));
        SetAutomation(button, text);
    }

    void SetSectionTitle(
        const Section& section,
        std::string_view key,
        std::wstring_view fallback)
    {
        const std::wstring text = L(key, fallback);
        section.title.Text(text);
        SetAutomation(section.root, text);
    }

    void RenderStatus()
    {
        if (closed)
            return;
        const std::wstring version = applicationVersion.empty()
            ? L("settings.about.version.unknown", L"Version unavailable")
            : L"SnowDesktop v" + applicationVersion;
        versionButton.Content(winrt::box_value(version));
        SetAutomation(versionButton, version,
            L("settings.page.debug.description",
                L"Click five times to unlock Debug."));
        checkUpdateButton.Visibility(packaged
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        SetButtonText(checkUpdateButton,
            "app.settings.check_update", L"Check for Updates");
        updatingControls = true;
        profileToggle.IsOn(profileEnabled);
        profileToggle.IsEnabled(!temporaryInitializationEnabled);
        environmentPicker.IsEnabled(!temporaryInitializationEnabled && !environments.empty());
        createEnvironmentButton.IsEnabled(!temporaryInitializationEnabled && environments.size() < 32);
        renameEnvironmentButton.IsEnabled(!temporaryInitializationEnabled && !environmentId.empty());
        std::vector<std::pair<std::wstring, std::wstring>> labels;
        for (const auto& environment : environments)
            labels.emplace_back(environment.id, environment.name.empty()
                ? L("settings.debug.profile.defaultName") : environment.name);
        if (labels != renderedEnvironmentLabels)
        {
            environmentPicker.Items().Clear();
            for (const auto& [id, name] : labels)
            {
                (void)id;
                environmentPicker.Items().Append(winrt::box_value(name));
            }
            renderedEnvironmentLabels = std::move(labels);
        }
        int selectedEnvironment = -1;
        for (std::size_t index = 0; index < environments.size(); ++index)
            if (environments[index].id == environmentId) selectedEnvironment = static_cast<int>(index);
        environmentPicker.SelectedIndex(selectedEnvironment);
        chooseDesktopButton.IsEnabled(!temporaryInitializationEnabled);
        clearProfileButton.IsEnabled(!temporaryInitializationEnabled);
        initializationToggle.IsEnabled(!profileEnabled);
        profileDataPath.Text(L("settings.debug.profile.data") + L"\n" + profileDirectory);
        desktopDirectoryRow.SetText(L("settings.debug.profile.desktop"), simulatedDesktop);
        autoCleanup.IsOn(retention.automatic);
        controls::SyncNumberBoxValue(rotation.number, retention.logMiB);
        controls::SyncNumberBoxValue(countLimit.number, retention.dumpCount);
        controls::SyncNumberBoxValue(sizeLimit.number, retention.dumpMiB);
        controls::SyncNumberBoxValue(dayLimit.number, retention.dumpDays);
        for (auto* item : {&countLimit, &sizeLimit, &dayLimit})
            item->row.SetEnabled(retention.automatic);
        auto defaults = Retention{};
        resetLogs.IsEnabled(retention.logMiB != defaults.logMiB && static_cast<bool>(actions.updateGeneral));
        defaults.logMiB = retention.logMiB;
        resetDumps.IsEnabled(retention != defaults && static_cast<bool>(actions.updateGeneral));
        allLogsToggle.IsOn(snowdesktop::diagnostics::NormalizeLogModules(logModules) ==
            snowdesktop::diagnostics::AllLogModules);
        for (const auto& entry : logEntries)
            entry.toggle.IsOn((logModules & snowdesktop::diagnostics::ModuleBit(entry.descriptor.module)) != 0);
        forceRestartToggle.IsOn(forceRestartEnabled);
        demoModeToggle.IsOn(demoModeEnabled);
        animationToggle.IsOn(animationDiagnosticsEnabled);
        touchSimulationToggle.IsOn(touchSimulationEnabled);
        touchSimulationRow.SetEnabled(!touchSimulationRecorder.Value().Empty());
        const bool touchStartFailed = touchSimulationEnabled && touchSimulationActive == false;
        touchSimulationRow.SetText(L("settings.debug.touchSimulation.title"),
            L(touchStartFailed ? "settings.debug.touchSimulation.unavailable" :
                "settings.debug.touchSimulation.description"));
        SetAutomation(touchSimulationToggle, touchSimulationRow.label.Text(), touchSimulationRow.help.Text());
        initializationToggle.IsOn(temporaryInitializationEnabled);
        updatingControls = false;
        animationStatus.Text(animationDiagnosticsStatus);
        animationStatus.Visibility(
            animationDiagnosticsEnabled &&
                !animationDiagnosticsStatus.empty()
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);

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

    void RefreshLocalizedText()
    {
        if (closed)
            return;
        credits.Header(winrt::box_value(L("settings.about.licensesAndCredits", L"Third-party notices and credits")));
        const auto noticeLabel = L("settings.about.thirdparty", L"Third-party notices");
        fullNotices.Content(winrt::box_value(noticeLabel));
        SetAutomation(fullNotices, noticeLabel);

        SetSectionTitle(introductionSection,
            "app.settings.about_snowdesktop", L"About SnowDesktop");
        introductionText.Text(L("app.settings.about_description"));
        SetSectionTitle(authorSection,
            "app.settings.author", L"Author");
        SetSectionTitle(copyrightSection,
            "app.settings.copyright", L"Copyright & License");
        copyrightText.Text(L("app.settings.copyright_notice"));
        licenseText.Text(L("app.settings.license_notice"));
        SetSectionTitle(profileSection,
            "app.settings.personal_homepages", L"Personal Profiles");
        SetSectionTitle(projectSection,
            "app.settings.project_url", L"Project URL");
        SetSectionTitle(communitySection,
            "app.settings.community", L"Community");
        SetSectionTitle(versionSection,
            "settings.about.version", L"Version and updates");
        versionRow.SetText(L("app.settings.version", L"Version"));
        SetSectionTitle(thirdPartySection,
            "app.settings.third_party_libs", L"Libraries and SDKs");
        SetSectionTitle(dataSection,
            "app.settings.third_party_data", L"Data");
        SetSectionTitle(fontSection,
            "app.settings.third_party_fonts", L"Interface Fonts");
        SetSectionTitle(referenceSection,
            "app.settings.reference_programs",
            L"Referenced and Adapted Projects");
        for (LinkEntry& link : links)
        {
            const std::wstring text = L(link.labelKey, link.fallback);
            link.button.Content(winrt::box_value(text));
            SetAutomation(link.button, text, HomeAboutLinkUri(link.target));
        }

        SetSectionTitle(logExportSection, "settings.logs.export.title", L"Diagnostic archive");
        SetSectionTitle(fileSection, "settings.logs.manage.title", L"File management");
        SetSectionTitle(logSection, "settings.logs.modules.title", L"Detailed logging by module");
        exportLogsRow.SetText(L("settings.logs.export.all"), L("settings.logs.export.description"));
        const auto exportLabel = L("settings.logs.export.button");
        exportLogsButton.Content(winrt::box_value(exportLabel));
        SetAutomation(exportLogsButton, exportLabel, exportLogsRow.help.Text());
        muxa::AutomationProperties::SetAutomationId(exportLogsButton, L"diagnostic-logs.export");
        autoCleanupRow.SetText(L("settings.logs.manage.automatic"), L("settings.logs.manage.hint"));
        const auto localizeLogSwitch = [on = winrt::box_value(L("app.interact.on")),
            off = winrt::box_value(L("app.interact.off"))](const muxc::ToggleSwitch& toggle) {
            toggle.OnContent(on);
            toggle.OffContent(off);
        };
        localizeLogSwitch(autoCleanup);
        localizeLogSwitch(allLogsToggle);
        SetAutomation(autoCleanup, autoCleanupRow.label.Text(), autoCleanupRow.help.Text());
        muxa::AutomationProperties::SetAutomationId(autoCleanup, L"diagnostic-logs.automatic");
        for (auto* item : {&rotation, &countLimit, &sizeLimit, &dayLimit})
        {
            const auto hint = item == &dayLimit ? L("settings.logs.manage.daysHint") :
                item == &rotation ? L("settings.logs.manage.rotateHint") : std::wstring{};
            item->row.SetText(L(item->key), hint);
            SetAutomation(item->number, item->row.label.Text(), hint);
            muxa::AutomationProperties::SetAutomationId(item->number, winrt::to_hstring(item->id));
        }
        SetButtonText(resetLogs, "app.settings.restore_default", L"Restore defaults");
        SetButtonText(resetDumps, "app.settings.restore_default", L"Restore defaults");
        SetAutomation(resetLogs, L("settings.logs.manage.rotate") + L" " + L("app.settings.restore_default"));
        SetAutomation(resetDumps, L("settings.logs.manage.dumps") + L" " + L("app.settings.restore_default"));
        muxa::AutomationProperties::SetAutomationId(resetLogs, L"diagnostic-logs.resetLogs");
        muxa::AutomationProperties::SetAutomationId(resetDumps, L"diagnostic-logs.resetDumps");
        allLogsRow.SetText(L("settings.debug.logs.all"), L("settings.debug.logs.description"));
        SetAutomation(moduleDisclosure, logSection.title.Text(), allLogsRow.help.Text());
        SetAutomation(allLogsToggle, allLogsRow.label.Text(), allLogsRow.help.Text());
        RenderLogExport();
        muxa::AutomationProperties::SetAutomationId(allLogsToggle, L"debug.logs.all");
        for (auto& entry : logEntries)
        {
            localizeLogSwitch(entry.toggle);
            entry.row.SetText(L(entry.descriptor.labelKey));
            SetAutomation(entry.toggle, entry.row.label.Text());
            muxa::AutomationProperties::SetAutomationId(entry.toggle,
                winrt::to_hstring("debug.logs." + std::string(entry.descriptor.id)));
        }
        SetSectionTitle(forceRestartSection, "app.settings.hotkey", L"Shortcut");
        forceRestartToggleRow.SetText(L("settings.debug.forceRestartHotkey"),
            L("settings.debug.forceRestartHotkey.description"));
        SetAutomation(forceRestartToggle, forceRestartToggleRow.label.Text(),
            forceRestartToggleRow.help.Text());
        forceRestartChordRow.SetText(L("app.settings.hotkey"));
        forceRestartRecorder.SetText(HotkeyText(L("settings.debug.forceRestartHotkey")));
        touchSimulationKeyRow.SetText(L("app.settings.hotkey"));
        auto touchRecorderText = HotkeyText(L("settings.debug.touchSimulation.title"));
        touchRecorderText.captureActive = L("settings.debug.touchSimulation.capture");
        touchRecorderText.mouseRight = L("settings.debug.touchSimulation.mouseRight");
        touchRecorderText.mouseMiddle = L("settings.debug.touchSimulation.mouseMiddle");
        touchRecorderText.mouseBack = L("settings.debug.touchSimulation.mouseBack");
        touchRecorderText.mouseForward = L("settings.debug.touchSimulation.mouseForward");
        touchSimulationRecorder.SetText(std::move(touchRecorderText));
        muxa::AutomationProperties::SetAutomationId(touchSimulationToggle, L"debug.touchSimulation");
        muxa::AutomationProperties::SetAutomationId(touchSimulationRecorder.FocusTarget(), L"debug.touchSimulation.hotkey");
        SetSectionTitle(debugProfileSection, "settings.debug.profile.title", L"Debug environment");
        profileRow.SetText(L("settings.debug.profile.enabled"), L("settings.debug.profile.description"));
        environmentRow.SetText(L("settings.debug.profile.environment"), L("settings.debug.profile.switchHint"));
        SetAutomation(environmentPicker, environmentRow.label.Text(), environmentRow.help.Text());
        createEnvironmentButton.Label(L("settings.debug.profile.create"));
        renameEnvironmentButton.Label(L("settings.debug.profile.rename"));
        SetAutomation(createEnvironmentButton, L("settings.debug.profile.create"));
        SetAutomation(renameEnvironmentButton, L("settings.debug.profile.rename"));
        SetAutomation(profileToggle, profileRow.label.Text(), profileRow.help.Text());
        SetButtonText(chooseDesktopButton, "settings.debug.profile.choose", L"Choose folder");
        SetAutomation(chooseDesktopButton, L("settings.debug.profile.desktop"), L("settings.debug.profile.chooseHint"));
        clearProfileRow.SetText(L("settings.debug.profile.clear"), L("settings.debug.profile.clearHint"));
        SetButtonText(clearProfileButton, "settings.debug.profile.clear", L"Clear debug data");
        SetAutomation(clearProfileButton, clearProfileRow.label.Text(), clearProfileRow.help.Text());
        SetSectionTitle(demoModeSection,
            "app.settings.demo_mode", L"Demo mode");
        demoModeRow.SetText(L("app.settings.demo_mode", L"Demo mode"),
            L("app.settings.demo_mode_hint"));
        SetAutomation(demoModeToggle,
            demoModeRow.label.Text(), demoModeRow.help.Text());
        SetSectionTitle(initializationSection,
            "settings.debug.initialization", L"Temporary initialization");
        initializationRow.SetText(
            L("settings.debug.initialization", L"Temporary initialization"),
            L("settings.debug.initialization.description"));
        SetAutomation(initializationToggle,
            initializationRow.label.Text(), initializationRow.help.Text());
        SetSectionTitle(animationSection,
            "app.settings.animation_diagnostics",
            L"Animation diagnostics (this session)");
        animationRow.SetText(
            L("app.settings.animation_diagnostics",
                L"Animation diagnostics (this session)"),
            L("app.settings.animation_diagnostics_desc"));
        SetAutomation(animationToggle,
            animationRow.label.Text(), animationRow.help.Text());
        resetUnlockRow.SetText(
            L("settings.debug.resetUnlock", L"Clear unlock state"),
            L("settings.debug.resetUnlock.description"));
        SetButtonText(resetUnlockButton,
            "settings.debug.resetUnlock", L"Clear unlock state");
        muxa::AutomationProperties::SetHelpText(
            resetUnlockButton, resetUnlockRow.help.Text());
        SetSectionTitle(crashSection,
            "app.settings.crash_test", L"Crash Test");
        crashTitle.Text(L("app.settings.crash_test", L"Crash Test"));
        crashDescription.Text(L("app.settings.crash_test_desc"));
        SetButtonText(crashButton,
            "app.settings.trigger_crash",
            L"Trigger Crash (Access Violation)");
        muxa::AutomationProperties::SetHelpText(
            crashButton, crashDescription.Text());
        SetAutomation(crashExpander,
            crashTitle.Text(), crashDescription.Text());
        RenderStatus();
    }

    void ResetStatusForGeneration()
    {
        statusRevision = 0;
        hasStatusRevision = false;
        applicationVersion.clear();
        packaged = false;
        animationDiagnosticsEnabled = false;
        touchSimulationActive.reset();
        touchSimulationEnabled = false;
        temporaryInitializationEnabled = false;
        profileEnabled = false;
        profileDirectory.clear();
        simulatedDesktop.clear();
        environments.clear();
        environmentId.clear();
        animationDiagnosticsStatus.clear();
        inventory = {};
        hasInventory = fileError = cleared = false;
        logExportBusy = false;
        logExportStatus = diagnostics::LogExportStatus::Cancelled;
        exportedLogsPath.clear();
        RenderLogExport();
    }

    void ApplySnapshot(const SettingsSnapshot& snapshot)
    {
        if (closed)
            return;
        const bool newGeneration =
            !hasSnapshot || generation != snapshot.generation;
        if (newGeneration)
        {
            generation = snapshot.generation;
            ResetStatusForGeneration();
        }
        hasSnapshot = true;
        if (newGeneration || generalRevision !=
                snapshot.domainRevisions.general)
        {
            generalRevision = snapshot.domainRevisions.general;
            retention = snapshot.values.general.diagnosticRetention;
            diagnostics::activeRetention.store(retention);
            logModules = snapshot.values.general.diagnosticLogModules;
            snowdesktop::diagnostics::SetLogModules(logModules);
            demoModeEnabled = snapshot.values.general.demoModeEnabled;
            forceRestartEnabled = snapshot.values.general.forceRestartHotkeyEnabled;
            forceRestartChord = {snapshot.values.general.forceRestartHotkeyModifiers,
                snapshot.values.general.forceRestartHotkeyVirtualKey};
            forceRestartRecorder.SetValidationContext(forceRestartEnabled, false);
            forceRestartRecorder.Root().IsEnabled(forceRestartEnabled);
            forceRestartChordRow.SetEnabled(forceRestartEnabled);
            forceRestartRecorder.SetValue(forceRestartChord, generation);
            touchSimulationEnabled = snapshot.values.general.touchSimulationEnabled;
            const HotkeyChord touchChord{snapshot.values.general.touchSimulationModifiers,
                snapshot.values.general.touchSimulationKey};
            if (newGeneration || touchSimulationRecorder.Value() != touchChord)
                touchSimulationRecorder.SetValue(touchChord, generation);
        }
        RenderStatus();
        if (newGeneration && CanInvokeLogs()) RunFileAction(FileAction::Inspect, Group::All);
    }

    [[nodiscard]] bool ApplyStatusPatch(
        const settings::HomeAboutStatusPatch& patch)
    {
        if (closed || !hasSnapshot || patch.generation != generation ||
            (hasStatusRevision && patch.revision <= statusRevision))
        {
            return false;
        }
        statusRevision = patch.revision;
        hasStatusRevision = true;
        if (patch.applicationVersion)
            applicationVersion = *patch.applicationVersion;
        if (patch.packaged)
            packaged = *patch.packaged;
        if (patch.animationDiagnosticsEnabled)
            animationDiagnosticsEnabled =
                *patch.animationDiagnosticsEnabled;
        if (patch.touchSimulationActive) touchSimulationActive = patch.touchSimulationActive;
        if (patch.temporaryInitializationEnabled)
            temporaryInitializationEnabled = *patch.temporaryInitializationEnabled;
        if (patch.debugProfileEnabled) profileEnabled = *patch.debugProfileEnabled;
        if (patch.debugDataDirectory) profileDirectory = *patch.debugDataDirectory;
        if (patch.debugDesktopDirectory) simulatedDesktop = *patch.debugDesktopDirectory;
        if (patch.debugEnvironments) environments = *patch.debugEnvironments;
        if (patch.debugEnvironmentId) environmentId = *patch.debugEnvironmentId;
        if (patch.animationDiagnosticsStatus)
            animationDiagnosticsStatus =
                *patch.animationDiagnosticsStatus;
        RenderStatus();
        return true;
    }

    [[nodiscard]] mux::FrameworkElement FocusTarget(
        SettingsPage page,
        std::string_view focusId) const noexcept
    {
        if (page == SettingsPage::About)
        {
            const auto link = [&](HomeAboutLink target) -> mux::FrameworkElement {
                for (const auto& entry : links)
                    if (entry.target == target) return entry.button;
                return versionButton;
            };
            if (focusId == "about.profile") return link(HomeAboutLink::Bilibili);
            if (focusId == "about.project") return link(HomeAboutLink::SourceRepository);
            if (focusId == "about.website") return link(HomeAboutLink::OfficialWebsite);
            if (focusId == "about.community") return link(HomeAboutLink::QqGroup);
            if (focusId == "about.thirdparty") return credits;
            return versionButton;
        }
        if (page == SettingsPage::Debug)
        {
            if (focusId == "debug.forceRestartHotkey") return forceRestartToggle;
            if (focusId == "debug.touchSimulation") return touchSimulationToggle;
            if (focusId == "debug.touchSimulation.hotkey") return touchSimulationRecorder.FocusTarget();
            if (focusId == "debug.forceRestartHotkey.hotkey")
                return forceRestartEnabled ? forceRestartRecorder.FocusTarget() : forceRestartToggle;
            if (focusId == "debug.profile") return profileToggle;
            if (focusId == "debug.environment") return environmentPicker;
            if (focusId == "debug.environment.create") return createEnvironmentButton;
            if (focusId == "debug.environment.rename") return renameEnvironmentButton;
            if (focusId == "debug.desktop") return chooseDesktopButton;
            if (focusId == "debug.clearProfile") return clearProfileButton;
            if (focusId == "debug.demo_mode") return demoModeToggle;
            if (focusId == "debug.initialization") return initializationToggle;
            if (focusId == "debug.animation") return animationToggle;
            if (focusId == "debug.resetUnlock") return resetUnlockButton;
            if (focusId == "debug.crash") return crashExpander;
            return animationToggle;
        }
        if (page == SettingsPage::DiagnosticLogs)
        {
            if (focusId == "diagnostic-logs.export") return exportLogsButton;
            if (focusId == "diagnostic-logs.exportText") return exportText;
            if (focusId == "diagnostic-logs.exportDumps") return exportDumps;
            if (focusId == "diagnostic-logs.automatic") return autoCleanup;
            if (focusId == "diagnostic-logs.refresh") return refreshFiles;
            for (const auto* item : {&runtimeFiles, &crashFiles, &dumpFiles})
                if (focusId == item->id)
                {
                    if (item->disclosure) return item->disclosure;
                    return item->row.root;
                }
            for (const auto* item : {&rotation, &countLimit, &sizeLimit, &dayLimit})
                if (focusId == item->id) return item->number;
            for (const auto& entry : logEntries)
                if (focusId == "debug.logs." + std::string(entry.descriptor.id)) return entry.toggle;
            return allLogsToggle;
        }
        return nullptr;
    }

    void Close() noexcept
    {
        if (closed)
            return;
        closed = true;
        active = false;
        logExportLifetime.reset();
        try
        {
            for (LinkEntry& link : links)
                link.button.Click(link.clickToken);
            fullNotices.Click(fullNoticesToken);
            for (auto& revoke : fileRevokers) revoke();
            fileRevokers.clear();
            exportLogsButton.Click(exportLogsToken);
            checkUpdateButton.Click(checkUpdateToken);
            versionButton.Click(versionClickToken);
            allLogsToggle.Toggled(allLogsToken);
            for (const auto& entry : logEntries) entry.toggle.Toggled(entry.token);
            profileToggle.Toggled(profileToken);
            environmentPicker.SelectionChanged(environmentSelectionToken);
            createEnvironmentButton.Click(createEnvironmentToken);
            renameEnvironmentButton.Click(renameEnvironmentToken);
            chooseDesktopButton.Click(chooseDesktopToken);
            clearProfileButton.Click(clearProfileToken);
            forceRestartToggle.Toggled(forceRestartToken);
            demoModeToggle.Toggled(demoModeToken);
            initializationToggle.Toggled(initializationToken);
            animationToggle.Toggled(animationToken);
            touchSimulationToggle.Toggled(touchSimulationToken);
            resetUnlockButton.Click(resetUnlockToken);
            crashButton.Click(crashToken);
        }
        catch (...)
        {
        }
        forceRestartRecorder.Close();
        touchSimulationRecorder.Close();
        actions = {};
        localize = {};
    }
};

HomeAboutPagePresenter::HomeAboutPagePresenter(
    LocalizeCallback localize,
    const mux::Style& cardStyle,
    const mux::Style& navigationCardStyle)
    : impl_(std::make_unique<Impl>(
          std::move(localize), cardStyle, navigationCardStyle))
{
}

HomeAboutPagePresenter::~HomeAboutPagePresenter()
{
    Close();
}

void HomeAboutPagePresenter::SetActions(HomeAboutPageActions actions)
{
    if (impl_ && !impl_->closed)
    {
        impl_->actions = std::move(actions);
        impl_->RenderLogExport();
        if (impl_->CanInvokeLogs() && !impl_->hasInventory)
            impl_->RunFileAction(Impl::FileAction::Inspect, Impl::Group::All);
    }
}

mux::UIElement HomeAboutPagePresenter::AboutContent() const noexcept
{
    return impl_ ? impl_->aboutRoot : nullptr;
}

mux::UIElement HomeAboutPagePresenter::DebugContent() const noexcept
{
    return impl_ ? impl_->debugRoot : nullptr;
}

mux::UIElement HomeAboutPagePresenter::DiagnosticLogsContent() const noexcept
{
    return impl_ ? impl_->logsRoot : nullptr;
}

void HomeAboutPagePresenter::ApplySnapshot(
    const SettingsSnapshot& snapshot)
{
    if (impl_)
        impl_->ApplySnapshot(snapshot);
}

bool HomeAboutPagePresenter::ApplyStatusPatch(
    const settings::HomeAboutStatusPatch& patch)
{
    return impl_ && impl_->ApplyStatusPatch(patch);
}

void HomeAboutPagePresenter::RefreshLocalizedText()
{
    if (impl_)
        impl_->RefreshLocalizedText();
}

void HomeAboutPagePresenter::Activate(SettingsPage page) noexcept
{
    if (!impl_ || impl_->closed)
        return;
    impl_->active = page == SettingsPage::About || page == SettingsPage::Debug ||
        page == SettingsPage::DiagnosticLogs;
    const bool enteringLogs = impl_->activePage != page || !impl_->hasInventory;
    impl_->activePage = page;
    if (enteringLogs && page == SettingsPage::DiagnosticLogs)
    {
        try { impl_->RunFileAction(Impl::FileAction::Inspect, Impl::Group::All); }
        catch (...) { impl_->logExportBusy = false; }
    }
}

void HomeAboutPagePresenter::Deactivate() noexcept
{
    if (impl_ && !impl_->closed)
    {
        impl_->forceRestartRecorder.CancelCapture();
        impl_->touchSimulationRecorder.CancelCapture();
        impl_->active = false;
        impl_->activePage = SettingsPage::Home;
    }
}

mux::FrameworkElement HomeAboutPagePresenter::FocusTarget(
    SettingsPage page,
    std::string_view focusId) const noexcept
{
    return impl_ ? impl_->FocusTarget(page, focusId) : nullptr;
}

bool HomeAboutPagePresenter::IsHotkeyCaptureActive() const noexcept
{
    return impl_ && !impl_->closed && impl_->active &&
        (impl_->forceRestartRecorder.IsCapturing() || impl_->touchSimulationRecorder.IsCapturing());
}

void HomeAboutPagePresenter::CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey)
{
    if (!IsHotkeyCaptureActive()) return;
    if (impl_->touchSimulationRecorder.IsCapturing())
        impl_->touchSimulationRecorder.CaptureRegisteredHotkey(modifiers, virtualKey);
    else
        impl_->forceRestartRecorder.CaptureRegisteredHotkey(modifiers, virtualKey);
}

void HomeAboutPagePresenter::Close() noexcept
{
    if (impl_)
        impl_->Close();
}

} // namespace snowdesktop::winui
