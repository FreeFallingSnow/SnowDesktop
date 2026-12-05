#include "pch.h"
#include "game_mode_page_presenter.h"
#include "application_rules_editor.h"
#include "dock/dock_fullscreen_policy.h"
#include "hotkey_recorder.h"
#include "settings/settings_snapshot.h"
#include "settings_presenter_controls.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <algorithm>
#include <array>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using presenter_controls::SettingRow;

struct GameModePagePresenter::Impl
{
    using Kind = ApplicationRulesEditor::Kind;
    using Paths = std::vector<std::wstring>;
    struct Switch
    {
        const char* key;
        const char* explanation;
        bool GameModeSettings::* field;
        muxc::ToggleSwitch control;
        SettingRow row;
        winrt::event_token token{};
    };

    Localize localize;
    std::function<void(std::uint64_t, SettingsUpdateMode, DockPageActions::DockEdit)> updateDock;
    decltype(DockPageActions::invokeHost) invokeHost;
    decltype(GeneralPageActions::commitGeneral) commitGeneral;
    decltype(GeneralPageActions::probeHotkey) probeHotkey;
    std::uint64_t generation = 0;
    HotkeyChord appliedHotkey;
    bool active = false, updating = false;
    muxc::StackPanel root, protectionRows, modeRows, maskRows;
    muxc::TextBlock protectionTitle, modeTitle, maskTitle;
    muxc::TextBlock overviewTitle;
    std::array<muxc::TextBlock, 4> overviewLabels;
    std::array<muxc::TextBlock, 4> overviewParagraphs;
    static constexpr std::array<const char*, 4> overviewLabelKeys{
        "settings.gameMode.overview.defaultLabel", "settings.gameMode.overview.whenLabel",
        "settings.gameMode.overlay.extreme.enter", "settings.dock.fullscreenPolicy"
    };
    static constexpr std::array<const char*, 4> overviewKeys{
        "settings.gameMode.overview.defaultBehavior", "settings.gameMode.overview.whenToUse",
        "settings.gameMode.overview.pauseDesktop", "settings.gameMode.overview.fullscreenProtection"
    };
    SettingRow hotkeyRow;
    HotkeyRecorder hotkey;
    SettingRow resourceTierRow;
    muxc::ComboBox resourceTier;
    winrt::event_token resourceTierToken{};
    std::array<Switch, 4> switches{{
        {"settings.gameMode.automatic", "settings.gameMode.automatic.description", &GameModeSettings::automatic},
        {"settings.gameMode.anyFullscreen", "", &GameModeSettings::anyFullscreen},
        {"settings.gameMode.maskDockWidgets", "", &GameModeSettings::maskDockWidgets},
        {"settings.gameMode.maskStatusInformation", "", &GameModeSettings::maskStatusInformation},
    }};
    ApplicationRulesEditor protection;
    ApplicationRulesEditor games;
    ApplicationRulesEditor fullscreenExclusions;

    static void ArrangeOverview(const muxc::Grid& grid, int columns)
    {
        grid.RowDefinitions().Clear();
        const auto items = grid.Children();
        for (int index = 0, count = static_cast<int>(items.Size()); index < count; ++index)
        {
            if (index % columns == 0)
            {
                muxc::RowDefinition row;
                row.Height(mux::GridLengthHelper::Auto());
                grid.RowDefinitions().Append(row);
            }
            const auto item = items.GetAt(index).as<mux::FrameworkElement>();
            muxc::Grid::SetRow(item, index / columns);
            muxc::Grid::SetColumn(item, index % columns);
            muxc::Grid::SetColumnSpan(item, columns == 1 ? 2 : 1);
        }
    }

    muxc::Border MakeOverview(const mux::Style& cardStyle)
    {
        muxc::Grid topics;
        topics.ColumnDefinitions().Append(muxc::ColumnDefinition{});
        topics.ColumnDefinitions().Append(muxc::ColumnDefinition{});
        topics.ColumnSpacing(24.0);
        topics.RowSpacing(10.0);
        for (std::size_t index = 0; index < overviewKeys.size(); ++index)
        {
            const auto& label = overviewLabels[index];
            const auto& description = overviewParagraphs[index];
            label.TextWrapping(mux::TextWrapping::Wrap);
            label.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            description.TextWrapping(mux::TextWrapping::Wrap);
            description.FontSize(13.0);
            description.Opacity(0.76);
            muxc::StackPanel topic;
            topic.Spacing(2.0);
            topic.Children().Append(label);
            topic.Children().Append(description);
            topics.Children().Append(topic);
        }
        ArrangeOverview(topics, 1);
        topics.SizeChanged([](const auto& sender, const mux::SizeChangedEventArgs& args) {
            constexpr float twoColumnWidth = 640.0f;
            const bool wide = args.NewSize().Width >= twoColumnWidth;
            if (wide != (args.PreviousSize().Width >= twoColumnWidth))
                ArrangeOverview(sender.template as<muxc::Grid>(), wide ? 2 : 1);
        });

        muxc::Border card, row;
        muxc::StackPanel rows;
        row.Child(topics);
        rows.Children().Append(row);
        presenter_controls::UpdateSettingsSubrows(rows, 0);
        row.Padding({16.0, 12.0, 16.0, 12.0});
        presenter_controls::InitializeSettingsGroup(card, overviewTitle, rows, cardStyle);
        return card;
    }

    Impl(Localize translate, const mux::Style& cardStyle)
        : localize(std::move(translate)),
          protection(Kind::DockFullscreen, localize,
              [this] { return Query(SettingsHostActions::Action::GetDockRunningApplications); },
              [this](const std::wstring& path, std::optional<DockFullscreenPolicy> policy) {
                  if (updateDock) updateDock(generation, SettingsUpdateMode::PreviewAndCommit,
                      [path, policy](DockSettings& dock) {
                          ApplicationRulesEditor::SetDockRule(dock.fullscreenExceptions, path, policy);
                      });
              },
              [this](DockFullscreenPolicy policy) {
                  if (updateDock) updateDock(generation, SettingsUpdateMode::PreviewAndCommit,
                      [policy](DockSettings& dock) { dock.fullscreenPolicy = policy; });
              }),
          games(Kind::Games, localize,
              [this] { return Query(SettingsHostActions::Action::GetGameModeRunningApplications); },
              [this](const std::wstring& path, std::optional<DockFullscreenPolicy> value) {
                  EditList(true, path, value.has_value());
              }),
          fullscreenExclusions(Kind::FullscreenExclusions, localize,
              [this] { return Query(SettingsHostActions::Action::GetGameModeRunningApplications); },
              [this](const std::wstring& path, std::optional<DockFullscreenPolicy> value) {
                  EditList(false, path, value.has_value());
              })
    {
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        muxc::Border protectionGroup, modeGroup, maskGroup;
        root.Children().Append(MakeOverview(cardStyle));

        protectionTitle.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        protection.AppendTo(protectionRows);
        presenter_controls::InitializeSettingsGroup(protectionGroup, protectionTitle, protectionRows, cardStyle);

        hotkey.Root().HorizontalAlignment(mux::HorizontalAlignment::Right);
        hotkeyRow.Initialize(hotkey.Root());
        hotkeyRow.SetCompactEditor();
        hotkeyRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        modeRows.Children().Append(hotkeyRow.root);
        hotkey.SetDefaultValue({});
        hotkey.SetValidationContext(true, false);
        hotkey.SetAvailabilityProbe([this](HotkeyChord chord, std::uint64_t version,
            std::uint64_t requestId, HotkeyAvailabilityCompletion done) {
                if (version == generation && probeHotkey)
                    probeHotkey(SettingsHostActions::HotkeyTarget::GameMode, chord, version, requestId, std::move(done));
                else done(false, L("app.settings.hotkey_conflict_system"));
            });
        hotkey.SetCommittedCallback([this](HotkeyChord chord) {
            if (active && commitGeneral)
                commitGeneral(generation, [chord](GeneralSettings& general) {
                    general.gameMode.hotkeyModifiers = chord.modifiers;
                    general.gameMode.hotkeyVirtualKey = chord.virtualKey;
                });
        });
        for (auto& item : switches)
        {
            item.row.Initialize(item.control);
            item.row.SetControlAlignment(mux::HorizontalAlignment::Right);
            const auto field = item.field;
            const bool maskOption = field == &GameModeSettings::maskDockWidgets ||
                field == &GameModeSettings::maskStatusInformation;
            (maskOption ? maskRows : modeRows).Children().Append(item.row.root);
            item.token = item.control.Toggled([this, field](
                const winrt::Windows::Foundation::IInspectable& sender, const mux::RoutedEventArgs&) {
                if (!active || updating || !commitGeneral) return;
                const bool enabled = sender.as<muxc::ToggleSwitch>().IsOn();
                commitGeneral(generation, [field, enabled](GeneralSettings& general) {
                    general.gameMode.*field = enabled;
                });
            });
            if (field == &GameModeSettings::anyFullscreen)
            {
                games.AppendTo(modeRows);
                fullscreenExclusions.AppendTo(modeRows);
            }
        }
        resourceTierRow.Initialize(resourceTier);
        resourceTierRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        maskRows.Children().Append(resourceTierRow.root);
        resourceTierToken = resourceTier.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = resourceTier.SelectedIndex();
            if (!active || updating || !commitGeneral || selected < 0) return;
            commitGeneral(generation, [selected](GeneralSettings& general) {
                general.gameMode.reclaimResources = selected == 1;
            });
        });
        presenter_controls::InitializeSettingsGroup(modeGroup, modeTitle, modeRows, cardStyle);
        presenter_controls::InitializeSettingsGroup(maskGroup, maskTitle, maskRows, cardStyle);
        root.Children().Append(modeGroup);
        root.Children().Append(maskGroup);
        root.Children().Append(protectionGroup);
        presenter_controls::UpdateSettingsSubrows(protectionRows, 0);
        presenter_controls::UpdateSettingsSubrows(modeRows, 0);
        presenter_controls::UpdateSettingsSubrows(maskRows, 0);
        RefreshText();
    }

    ~Impl()
    {
        hotkey.Close();
        resourceTier.SelectionChanged(resourceTierToken);
        for (auto& item : switches) item.control.Toggled(item.token);
    }

    std::wstring L(std::string_view key) const { return localize(key); }

    std::vector<DockFullscreenApplication> Query(SettingsHostActions::Action action)
    {
        if (!invokeHost) return {};
        SettingsHostActions::Request request;
        request.action = action;
        auto result = invokeHost(generation, request);
        return result.Succeeded() ? std::move(result.dockApplications) : std::vector<DockFullscreenApplication>{};
    }

    void EditList(bool isGame, const std::wstring& path, bool adding)
    {
        if (!active || !commitGeneral) return;
        commitGeneral(generation, [isGame, path, adding](GeneralSettings& general) {
            auto& target = isGame ? general.gameMode.games : general.gameMode.fullscreenExclusions;
            auto& other = isGame ? general.gameMode.fullscreenExclusions : general.gameMode.games;
            const auto matches = [&](const std::wstring& entry) { return dock_fullscreen::SameExecutable(entry, path); };
            if (!adding)
            {
                std::erase_if(target, matches);
                return;
            }
            if (target.size() >= GameModeSettings::MaxApplications ||
                std::any_of(target.begin(), target.end(), matches)) return;
            target.push_back(path);
            std::erase_if(other, matches);
        });
    }

    void RefreshText()
    {
        modeTitle.Text(L("settings.gameMode.activationSection"));
        maskTitle.Text(L("settings.gameMode.maskSection"));
        protectionTitle.Text(L("settings.dock.fullscreenPolicy"));
        overviewTitle.Text(L("settings.gameMode.overview.title"));
        for (std::size_t index = 0; index < overviewKeys.size(); ++index)
        {
            overviewLabels[index].Text(L(overviewLabelKeys[index]));
            overviewParagraphs[index].Text(L(overviewKeys[index]));
        }
        protection.RefreshText();
        games.RefreshText();
        fullscreenExclusions.RefreshText();
        hotkeyRow.SetText(L("settings.gameMode.hotkey"), L("settings.gameMode.hotkey.description"));
        HotkeyRecorderText text;
        text.automationName = hotkeyRow.label.Text();
        text.idleHint = L("app.settings.hotkey_capture_help");
        text.captureHint = L("app.settings.hotkey_press");
        text.checking = L("app.settings.hotkey_status_recording");
        text.available = L("app.settings.hotkey_available");
        text.conflict = L("app.settings.hotkey_status_conflict");
        text.cleared = text.none = L("app.settings.hotkey_not_set");
        text.captureActive = L("app.settings.hotkey_capture_active");
        text.notSetWarning = L("app.settings.hotkey_not_set_warning");
        text.availableStatus = L("app.settings.hotkey_status_available");
        text.inUseStatus = L("app.settings.hotkey_status_in_use");
        text.noModifierStatus = L("app.settings.hotkey_status_no_modifier");
        text.noModifierWarning = L("app.settings.hotkey_no_modifier_warning");
        text.systemConflict = L("app.settings.hotkey_conflict_system");
        text.apply = L("app.settings.apply");
        text.cancel = L("app.settings.cancel");
        text.edit = L("app.settings.hotkey_edit");
        text.clear = L("app.settings.widget.clear");
        text.restoreDefault = L("app.settings.restore_default");
        hotkey.SetText(std::move(text));
        resourceTierRow.SetText(L("settings.gameMode.resourceTier"),
            L("settings.gameMode.resourceTier.description"));
        muxa::AutomationProperties::SetName(resourceTier, resourceTierRow.label.Text());
        const auto selected = std::max(0, resourceTier.SelectedIndex());
        const bool wasUpdating = updating;
        updating = true;
        resourceTier.Items().Clear();
        resourceTier.Items().Append(winrt::box_value(L("settings.gameMode.resourceTier.standard")));
        resourceTier.Items().Append(winrt::box_value(L("settings.gameMode.resourceTier.low")));
        resourceTier.SelectedIndex(selected);
        updating = wasUpdating;
        for (auto& item : switches)
        {
            item.row.SetText(L(item.key), *item.explanation ? L(item.explanation) : std::wstring{});
            muxa::AutomationProperties::SetName(item.control, item.row.label.Text());
        }
    }
};

GameModePagePresenter::GameModePagePresenter(Localize localize, const mux::Style& cardStyle)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle)) {}
GameModePagePresenter::~GameModePagePresenter() = default;

void GameModePagePresenter::SetActions(const DockPageActions& dock, const GeneralPageActions& general)
{
    impl_->updateDock = dock.updateDock;
    impl_->invokeHost = dock.invokeHost;
    impl_->commitGeneral = general.commitGeneral;
    impl_->probeHotkey = general.probeHotkey;
}

void GameModePagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    const bool generationChanged = impl_->generation != snapshot.generation;
    impl_->generation = snapshot.generation;
    const auto& game = snapshot.values.general.gameMode;
    impl_->updating = true;
    impl_->resourceTier.SelectedIndex(game.reclaimResources ? 1 : 0);
    for (auto& item : impl_->switches) item.control.IsOn(game.*item.field);
    const HotkeyChord chord{game.hotkeyModifiers, game.hotkeyVirtualKey};
    if (generationChanged || impl_->appliedHotkey != chord)
    {
        impl_->appliedHotkey = chord;
        impl_->hotkey.SetValue(chord, impl_->generation);
    }
    const auto& dock = snapshot.values.dock;
    impl_->protection.Apply(dock.fullscreenPolicy, dock.fullscreenExceptions);
    impl_->games.Apply(game.games);
    impl_->fullscreenExclusions.Apply(game.fullscreenExclusions);
    impl_->updating = false;
}

void GameModePagePresenter::SetActive(bool active)
{
    impl_->active = active;
    if (!active) impl_->hotkey.CancelCapture();
    impl_->protection.SetAvailability(active, true);
    impl_->games.SetAvailability(active, true);
    impl_->fullscreenExclusions.SetAvailability(active, true);
}

void GameModePagePresenter::RefreshText() { impl_->RefreshText(); }
bool GameModePagePresenter::IsHotkeyCaptureActive() const noexcept { return impl_->hotkey.IsCapturing(); }
void GameModePagePresenter::CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey)
{ impl_->hotkey.CaptureRegisteredHotkey(modifiers, virtualKey); }
mux::UIElement GameModePagePresenter::Content() const { return impl_->root; }

mux::FrameworkElement GameModePagePresenter::FocusTarget(std::string_view id) const
{
    if (id == "gameMode.hotkey") return impl_->hotkey.FocusTarget();
    if (id == "gameMode.reclaimResources") return impl_->resourceTier;
    if (id == "gameMode.games") return impl_->games.FocusTarget(false);
    if (id == "gameMode.fullscreenExclusions") return impl_->fullscreenExclusions.FocusTarget(false);
    if (id == "gameMode.dockProtection") return impl_->protection.FocusTarget(true);
    if (id == "gameMode.dockExceptions") return impl_->protection.FocusTarget(false);
    for (const auto& item : impl_->switches)
        if (std::string_view(item.key).substr(sizeof("settings.") - 1) == id) return item.control;
    return nullptr;
}
}
