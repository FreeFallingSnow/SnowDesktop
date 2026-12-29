#pragma once
#include <algorithm>
#include "theme_library_actions.h"
#include "theme_edit_state.h"
#include "appearance_sections.h"
#include "theme/theme_library_settings.h"
#include "theme/theme_workshop_tags.h"
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.System.h>
#include <atomic>
#include <array>
#include <cmath>
#include <cwctype>
#include <memory>
#include <limits>
#include <optional>

namespace snowdesktop::winui::theme_controls
{
namespace x = winrt::Microsoft::UI::Xaml;
namespace c = winrt::Microsoft::UI::Xaml::Controls;
// One form per appearance source. Refreshes never replace an unsaved draft.
// Appearance forms extend the original selector; management owns library actions.
class ThemeLibraryControls final
{
public:
    using Localize = std::function<std::wstring(std::string_view)>;
    // Sibling selectors use the same read-only library request. Share it only
    // for one synchronous pass so the next activation sees external edits.
    struct RefreshBatch
    {
        std::optional<ThemeLibraryResult> result;
    };
    ThemeLibraryControls(Localize localize, std::string target, bool transfer = false,
        c::ComboBox existing = nullptr, int modeCount = 0, int customIndex = -1, x::Style cardStyle = nullptr)
        : localize_(std::move(localize)), target_(std::move(target)), transfer_(transfer),
          modeCount_(modeCount), customIndex_(customIndex), cardStyle_(cardStyle)
    {
        choice_ = existing ? existing : c::ComboBox{};
        root_.Spacing(8);
        if (transfer_)
        {
            entries_ = c::StackPanel{};
            filterLabel_ = c::TextBlock{};
            filterChoice_ = c::ComboBox{};
            empty_ = c::TextBlock{};
            commands_ = c::Grid{};
            c::StackPanel filters;
            filters.Orientation(c::Orientation::Horizontal);
            filters.Spacing(12);
            filterLabel_.VerticalAlignment(x::VerticalAlignment::Center);
            filters.VerticalAlignment(x::VerticalAlignment::Center);
            filterChoice_.VerticalAlignment(x::VerticalAlignment::Center);
            filterChoice_.Width(180);
            filters.Children().Append(filterLabel_);
            filters.Children().Append(filterChoice_);
            c::Grid toolbar;
            toolbar.ColumnSpacing(8);
            c::ColumnDefinition filterColumn, commandColumn;
            filterColumn.Width(x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star));
            commandColumn.Width(x::GridLengthHelper::Auto());
            toolbar.ColumnDefinitions().Append(filterColumn);
            toolbar.ColumnDefinitions().Append(commandColumn);
            commands_.HorizontalAlignment(x::HorizontalAlignment::Right);
            commands_.VerticalAlignment(x::VerticalAlignment::Center);
            commands_.ColumnSpacing(8);
            commands_.Width(432);
            for (int index = 0; index < 2; ++index)
            {
                c::RowDefinition row; row.Height(x::GridLengthHelper::Auto()); toolbar.RowDefinitions().Append(row);
            }
            c::Grid::SetColumn(commands_, 1);
            toolbar.Children().Append(filters);
            toolbar.Children().Append(commands_);
            const auto weakCommands = winrt::make_weak(commands_);
            const auto weakCommandColumn = winrt::make_weak(commandColumn);
            const auto layoutToken = toolbar.SizeChanged([weakCommands, weakCommandColumn](const auto& sender, const x::SizeChangedEventArgs& args) {
                if (const auto commands = weakCommands.get())
                {
                    const bool stacked = args.NewSize().Width < 760.0;
                    int visible = 0;
                    for (const auto child : commands.Children()) if (child.Visibility() == x::Visibility::Visible) ++visible;
                    commands.Width(stacked ? std::numeric_limits<double>::quiet_NaN() : 144.0 * visible);
                    commands.HorizontalAlignment(stacked ? x::HorizontalAlignment::Stretch : x::HorizontalAlignment::Right);
                    c::Grid::SetColumn(commands, stacked ? 0 : 1);
                    c::Grid::SetColumnSpan(commands, stacked ? 2 : 1);
                    c::Grid::SetRow(commands, stacked ? 1 : 0);
                    if (const auto column = weakCommandColumn.get())
                        column.Width(stacked ? x::GridLength{0, x::GridUnitType::Pixel} : x::GridLengthHelper::Auto());
                    if (const auto grid = sender.template try_as<c::Grid>()) grid.RowSpacing(stacked ? 12 : 0);
                }
            });
            revoke_.push_back([toolbar, layoutToken] { toolbar.SizeChanged(layoutToken); });
            c::Border toolbarSurface;
            if (cardStyle_) toolbarSurface.Style(cardStyle_);
            else presenter_controls::StyleSettingsCard(toolbarSurface);
            toolbarSurface.Child(toolbar);
            root_.Children().Append(toolbarSurface);
            const auto token = filterChoice_.SelectionChanged([this](const auto&, const auto&) {
                if (syncing_ || closed_ || busy_) return;
                const int index = filterChoice_.SelectedIndex();
                if (index < 0 || index > static_cast<int>(FilterTab::Icon)) return;
                filter_ = static_cast<FilterTab>(index);
                RefreshChoices();
            });
            revoke_.push_back([control = filterChoice_, token] { control.SelectionChanged(token); });
            entries_.Spacing(8); root_.Children().Append(entries_);
            empty_.TextWrapping(x::TextWrapping::Wrap); root_.Children().Append(empty_);
        }
        choice_.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        if (transfer_)
        {
            AddCommand(ThemeLibraryCommand::Import, "themeLibrary.import");
            AddCommand(ThemeLibraryCommand::OpenWorkshop, "themeLibrary.openWorkshop");
            AddCommand(ThemeLibraryCommand::SyncSubscriptions, "themeLibrary.sync");
        }
        else
        {
            saveBody_ = AppearanceSections::Section(saveRoot_, saveTitle_, &disclosures_, true);
            const auto disclosure = disclosures_.front();
            const auto expanding = disclosure.Expanding([this](const auto&, const auto&) {
                EnsureSaveFields();
            });
            revoke_.push_back([disclosure, expanding] { disclosure.Expanding(expanding); });
        }
        feedback_.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(feedback_); root_.Children().Append(feedback_);
        if (!transfer_) root_.Visibility(x::Visibility::Collapsed);
        const auto feedbackClosed = feedback_.Closed([this](const auto&, const auto&) {
            if (!transfer_) root_.Visibility(x::Visibility::Collapsed);
        });
        revoke_.push_back([control = feedback_, feedbackClosed] { control.Closed(feedbackClosed); });
        const auto choiceToken = choice_.SelectionChanged([this](const auto&, const auto&) {
            if (syncing_) return;
            PatchButtons();
        });
        revoke_.push_back([control = choice_, choiceToken] { control.SelectionChanged(choiceToken); });
        RefreshOnOpen(choice_);
        LocalizeText();
    }
    ~ThemeLibraryControls() { Close(); }
    x::UIElement Content() const { return root_; }
    x::UIElement SaveContent() const { return saveRoot_; }
    void SetInlineSurface()
    {
        for (const auto& disclosure : disclosures_)
            presenter_controls::StyleInlineSettingsExpander(disclosure);
    }
    x::FrameworkElement Choice() const { return transfer_ ? x::FrameworkElement{entries_} : x::FrameworkElement{choice_}; }
    x::UIElement SelectionContent()
    {
        c::Grid row;
        c::ColumnDefinition selector, action; action.Width(x::GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(selector); row.ColumnDefinitions().Append(action);
        c::Grid::SetColumn(editButton_, 1); row.Children().Append(choice_); row.Children().Append(editButton_);
        editButton_.Margin({8, 0, 0, 0});
        const auto token = editButton_.Click([this](const auto&, const auto&) {
            BeginEdit();
        });
        revoke_.push_back([button = editButton_, token] { button.Click(token); });
        editButton_.Content(winrt::box_value(L("themeLibrary.edit"))); PatchButtons(); return row;
    }
    void BeginEdit()
    {
        if (closed_ || busy_) return;
        const auto source = SelectionEditSource(library_, Selected(), followSource_, choice_.SelectedIndex() == 0 && !Global());
        if (!source.theme) return;
        if (Selected()) choice_.SelectedIndex(customIndex_);
        else if (boundBegin_) boundBegin_();
    }
    bool EditingBound() const { return inheritedCustom_ && !Selected() && choice_.SelectedIndex() == 0; }
    bool CustomSelected() const { return !transfer_ && !Selected() && (choice_.SelectedIndex() == customIndex_ || EditingBound()); }
    bool HasSavedSelection() const { return Selected() != nullptr; }
    void SetCustomContent(std::initializer_list<x::UIElement> elements) { customContent_.assign(elements); PatchButtons(); }
    void SetInheritedCustom(bool value, EditSource source = {})
    {
        followSource_ = source;
        if (!Global() && !transfer_ && choice_.Items().Size())
        {
            std::wstring name = source.theme ? (themes::Builtin(source.theme->id) ? Label(*source.theme) :
                std::wstring(winrt::to_hstring(source.theme->name).c_str())) : L("app.settings.custom");
            auto label = L("themeLibrary.globalBinding"); const auto at = label.find(L"{0}");
            if (at != std::wstring::npos) label.replace(at, 3, name);
            const bool syncing = syncing_; syncing_ = true;
            auto selected = choice_.SelectedIndex();
            if (selected < 0 && nativeIndex_ >= 0 && nativeIndex_ < modeCount_) selected = nativeIndex_;
            if (winrt::unbox_value_or<winrt::hstring>(choice_.Items().GetAt(0), winrt::hstring{}) != winrt::hstring(label))
            {
                choice_.Items().SetAt(0, winrt::box_value(label));
            }
            // Replacing the selected WinUI item clears the selection.
            if (choice_.SelectedIndex() != selected) choice_.SelectedIndex(selected);
            syncing_ = syncing;
        }
        const bool before = inheritedCustom_;
        inheritedCustom_ = value;
        if (value && (!before || (source.theme ? source.theme->id : std::string{}) != (edit_.theme ? edit_.theme->id : std::string{})))
        { edit_ = std::move(source); LoadDraft(); }
        else if (!value && before && choice_.SelectedIndex() != customIndex_)
        { edit_.Reset(); if (name_) name_.Text(L""); }
        PatchButtons();
    }
    EditSource BoundSource(themes::Kind kind) const
    {
        const auto found = boundSources_.find(kind);
        if (found != boundSources_.end()) return found->second;
        if (const auto selected = Selected())
        {
            // A source switch can update a current global binding without
            // rewriting the authored parent's package. Show that exact applied
            // snapshot, including its selected child identities.
            if (!editing_ && current_)
            {
                EditSource applied; applied.Begin(library_, target_);
                if (applied.theme && applied.theme->id == selected->id &&
                    themes::AppliedAppearanceMatches(applied.theme->appearance, current_->appearance))
                    return applied.Bound(kind);
            }
            EditSource parent; parent.theme = *selected; std::string error;
            if (themes::Export(library_, selected->id, parent.snapshot, error)) return parent.Bound(kind);
        }
        if (Global() && !editing_ && nativeIndex_ >= 0 && nativeIndex_ < 7)
        {
            static constexpr const char* presets[]{"dark", "light", "glass-dark", "glass-light", "glass-transparent", "acrylic-dark", "acrylic-light"};
            EditSource parent; parent.theme = themes::Builtin(std::string("builtin/global/") + presets[nativeIndex_]);
            return parent.Bound(kind);
        }
        return edit_.Bound(kind);
    }
    void UseCurrentBinding(themes::Kind kind)
    {
        if (!Global() || !CustomSelected()) return;
        EnsureSaveFields();
        (kind == themes::Kind::QuickPanel ? quick_ : popup_).SelectedIndex(0);
    }
    void AdoptBinding(themes::Kind kind, const themes::Theme& child)
    {
        if (!Global() || !CustomSelected()) return;
        EditSource source; source.theme = child; source.snapshot.emplace(child.id, child);
        boundSources_[kind] = std::move(source);
        EnsureSaveFields();
        Refresh();
        SelectBinding(kind == themes::Kind::QuickPanel ? quick_ : popup_,
            kind == themes::Kind::QuickPanel ? quickChoices_ : popupChoices_, child.id);
    }
    void SetBoundActions(std::function<void(const themes::Theme&)> saved, std::function<void(const themes::Theme&)> cancel,
        std::function<void()> begin)
    { boundSaved_ = std::move(saved); boundCancel_ = std::move(cancel); boundBegin_ = std::move(begin); }
    void SetBindingChanged(std::function<void(const themes::Theme&)> changed) { bindingChanged_ = std::move(changed); }
    bool Synchronizing() const { return syncing_ || busy_; }
    void SetNativeChoiceCount(int count) { modeCount_ = count; }
    void SetNoOverrideChoice(int index) { noOverrideIndex_ = index; }
    int NativeSelection() const { return Selected() ? customIndex_ : choice_.SelectedIndex(); }
    // The controller values and last successful library reference are authoritative.
    void SyncSelection(int nativeIndex, const SettingsValues& values)
    {
        RefreshBatch batch;
        SyncSelection(nativeIndex, values, batch);
    }
    void SyncSelection(int nativeIndex, const SettingsValues& values, RefreshBatch& batch)
    {
        nativeIndex_ = nativeIndex;
        current_ = themes::CaptureTarget(target_, values);
        Refresh(batch);
    }
    void SyncSelection(int nativeIndex, const SettingsValues& values, const ThemeLibraryResult& result)
    {
        nativeIndex_ = nativeIndex;
        current_ = themes::CaptureTarget(target_, values);
        if (result.succeeded)
        {
            library_ = result.library;
            sharing_ = result.sharingAvailable;
            workshop_ = result.workshopAvailable;
            publishedUrls_ = result.publishedUrls;
        }
        RefreshChoices();
    }
    bool ApplySelection()
    {
        if (Synchronizing()) return true;
        const auto selected = Selected();
        if (!selected)
        {
            const bool enteringCustom = choice_.SelectedIndex() == customIndex_;
            auto source = edit_;
            if (enteringCustom && !editing_)
            {
                if (followSource_.theme && nativeIndex_ == 0) source = followSource_;
                else if (!inheritedCustom_) source.Begin(library_, target_);
            }
            if (enteringCustom && source.theme && Subscribed(source.theme->id))
            {
                if (nativeIndex_ == 0) { syncing_ = true; choice_.SelectedIndex(0); syncing_ = false; }
                else RefreshChoices(source.theme->id);
                Feedback({false, {}, {}, L("themeLibrary.copyRequired")}); return true;
            }
            if (enteringCustom && source.theme && themes::Builtin(source.theme->id)) source.Reset();
            else if (!enteringCustom) source.Reset();
            const auto reference = library_.references.find(target_);
            if (choice_.SelectedIndex() != noOverrideIndex_ &&
                reference != library_.references.end() && !reference->second.id.empty() && action_)
            {
                ThemeLibraryRequest request; request.command = ThemeLibraryCommand::Detach; request.target = target_;
                const auto result = action_(generation_, request);
                if (!result.succeeded) { RefreshChoices(); Feedback(result); return true; }
                library_ = result.library;
            }
            if (enteringCustom && !editing_) { edit_ = std::move(source); LoadDraft(); }
            else if (!enteringCustom) { edit_.Reset(); boundSources_.clear(); if (name_) name_.Text(L""); }
            editing_ = enteringCustom;
            if (enteringCustom) CollapseCustom();
            nativeIndex_ = choice_.SelectedIndex(); PatchButtons(); return false;
        }
        Run(ThemeLibraryCommand::Apply, selected->id);
        return true;
    }
    void SetAuthoringEnabled(bool enabled) { authoringEnabled_ = enabled; PatchButtons(); }
    void SetActions(ThemeLibraryAction action, ThemeLibraryAsyncAction async, std::function<bool()> flush)
    { action_ = std::move(action); async_ = std::move(async); flush_ = std::move(flush); }
    void SetChanged(std::function<void()> changed) { changed_ = std::move(changed); }
    void SetGeneration(std::uint64_t generation)
    {
        if (generation_ != generation)
        {
            for (auto disclosure : disclosures_) disclosure.IsExpanded(false);
            edit_.Reset(); followSource_.Reset(); boundSources_.clear(); editing_ = false; customVisible_ = false;
        }
        generation_ = generation;
    }
    void Refresh()
    {
        RefreshBatch batch;
        Refresh(batch);
    }
    void Refresh(RefreshBatch& batch)
    {
        if (!action_ || !generation_ || closed_) return;
        if (!batch.result) batch.result = action_(generation_, {});
        const auto& result = *batch.result;
        if (result.succeeded) { library_ = result.library; sharing_ = result.sharingAvailable; workshop_ = result.workshopAvailable; publishedUrls_ = result.publishedUrls; RefreshChoices(); }
        else Feedback(result);
    }
    void Reveal() const { if (!transfer_) disclosures_.front().IsExpanded(true); }
    void LocalizeText()
    {
        if (transfer_)
        {
            empty_.Text(L("themeLibrary.empty"));
            constexpr const char* keys[]{"themeLibrary.all", "themeLibrary.global", "themeLibrary.dock", "themeLibrary.statusBar",
                "themeLibrary.taskbar", "themeLibrary.quickPanel", "themeLibrary.popup", "themeLibrary.icon"};
            const bool previous = syncing_; syncing_ = true;
            filterLabel_.Text(L("themeLibrary.type"));
            x::Automation::AutomationProperties::SetName(filterChoice_, filterLabel_.Text());
            filterChoice_.Items().Clear();
            for (const auto* key : keys) filterChoice_.Items().Append(winrt::box_value(L(key)));
            filterChoice_.SelectedIndex(static_cast<int>(filter_));
            syncing_ = previous;
        }
        editButton_.Content(winrt::box_value(L("themeLibrary.edit")));
        if (name_) LocalizeSaveFields();
        for (auto& button : buttons_) SetButtonText(button.control, L(button.key));
        RefreshChoices();
    }
    void Close()
    {
        if (closed_) return;
        closed_ = true; alive_->store(false);
        for (auto& revoke : revoke_) revoke();
        if (transfer_) ClearEntries();
        revoke_.clear(); action_ = {}; async_ = {}; flush_ = {}; changed_ = {}; boundSaved_ = {}; boundCancel_ = {}; boundBegin_ = {}; bindingChanged_ = {};
    }
private:
    Localize localize_;
    std::string target_;
    bool transfer_ = false, syncing_ = false, busy_ = false, sharing_ = false, workshop_ = false, closed_ = false;
    int modeCount_ = 0, customIndex_ = -1, nativeIndex_ = -1, noOverrideIndex_ = -1;
    std::optional<themes::Theme> current_;
    std::uint64_t generation_ = 0;
    ThemeLibraryAction action_;
    ThemeLibraryAsyncAction async_;
    std::function<bool()> flush_;
    std::function<void()> changed_;
    std::function<void()> boundBegin_;
    std::function<void(const themes::Theme&)> boundSaved_, boundCancel_, bindingChanged_;
    std::shared_ptr<std::atomic_bool> alive_ = std::make_shared<std::atomic_bool>(true);
    themes::Library library_;
    std::map<std::string, std::string> publishedUrls_;
    std::map<std::string, std::string> managementVersions_;
    std::vector<themes::Theme> choices_, quickChoices_, popupChoices_;
    c::StackPanel root_, saveRoot_, saveBody_{nullptr};
    c::TextBlock saveTitle_{nullptr};
    c::ComboBox choice_{nullptr}, quick_{nullptr}, popup_{nullptr};
    c::StackPanel entries_{nullptr};
    x::Style cardStyle_{nullptr};
    struct CardCommand { ThemeLibraryCommand command; std::string id; c::Control control; };
    std::vector<CardCommand> cardCommands_;
    std::vector<std::function<void()>> cardRevoke_;
    c::TextBlock filterLabel_{nullptr};
    c::ComboBox filterChoice_{nullptr};
    FilterTab filter_ = FilterTab::All;
    c::TextBlock empty_{nullptr};
    c::Button cancel_{nullptr};
    EditSource edit_;
    std::map<themes::Kind, EditSource> boundSources_;
    EditSource followSource_;
    bool authoringEnabled_ = true;
    bool editing_ = false, inheritedCustom_ = false, customVisible_ = false;
    std::vector<x::UIElement> customContent_;
    c::TextBox name_{nullptr};
    c::Button editButton_;
    presenter_controls::SettingRow nameRow_, scopeRow_, quickRow_, popupRow_;
    c::Grid saveActions_{nullptr};
    std::array<c::CheckBox, 3> scopeChecks_{nullptr, nullptr, nullptr};
    std::vector<c::Expander> disclosures_;
    c::Grid commands_{nullptr};
    c::InfoBar feedback_, saveFeedback_{nullptr};
    struct Command { ThemeLibraryCommand command; const char* key; c::Button control; };
    struct SaveButton { ThemeLibraryCommand command; const char* key; c::Button control; };
    std::vector<Command> buttons_;
    std::vector<SaveButton> saveButtons_;
    std::vector<std::function<void()>> revoke_;

    void RefreshOnOpen(const c::ComboBox& control)
    {
        const auto token = control.DropDownOpened([this](const auto&, const auto&) { Refresh(); });
        revoke_.push_back([control, token] { control.DropDownOpened(token); });
    }

    // Only the preset selector and disclosure belong to the initial view.
    // Edits can establish bindings before the user opens the save form.
    void EnsureSaveFields()
    {
        if (name_ || closed_ || transfer_) return;
        name_ = c::TextBox{};
        saveActions_ = c::Grid{};
        cancel_ = c::Button{};
        name_.MaxLength(128); nameRow_.Initialize(name_); saveBody_.Children().Append(nameRow_.root);
        if (Global())
        {
            quick_ = c::ComboBox{};
            popup_ = c::ComboBox{};
            for (const auto& combo : {quick_, popup_})
            {
                combo.HorizontalAlignment(x::HorizontalAlignment::Stretch);
                RefreshOnOpen(combo);
            }
            c::StackPanel scopes; scopes.Spacing(8);
            scopes.HorizontalAlignment(x::HorizontalAlignment::Right);
            for (auto& check : scopeChecks_)
            {
                check = c::CheckBox{};
                check.MinWidth(0);
                check.IsChecked(true); scopes.Children().Append(check);
                const auto checked = check.Checked([this](const auto&, const auto&) { PatchBindings(); });
                const auto unchecked = check.Unchecked([this](const auto&, const auto&) { PatchBindings(); });
                revoke_.push_back([check, checked, unchecked] { check.Checked(checked); check.Unchecked(unchecked); });
            }
            scopeRow_.Initialize(scopes);
            scopeRow_.SetCompactEditor();
            scopeRow_.SetControlAlignment(x::HorizontalAlignment::Right);
            saveBody_.Children().Append(scopeRow_.root);
            quickRow_.Initialize(quick_); popupRow_.Initialize(popup_);
            saveBody_.Children().Append(quickRow_.root); saveBody_.Children().Append(popupRow_.root);
            for (auto [combo, kind] : {std::pair{quick_, themes::Kind::QuickPanel}, {popup_, themes::Kind::Popup}})
            {
                const auto token = combo.SelectionChanged([this, combo, kind](const auto&, const auto&) {
                    if (syncing_ || !editing_ || !CustomSelected()) return;
                    const auto id = Binding(combo, kind == themes::Kind::QuickPanel ? quickChoices_ : popupChoices_);
                    if (const auto child = themes::Resolve(library_.themes, id))
                    {
                        EditSource source; source.theme = child; source.snapshot.emplace(child->id, *child);
                        boundSources_[kind] = std::move(source);
                        if (bindingChanged_) bindingChanged_(*child);
                    }
                });
                revoke_.push_back([combo, token] { combo.SelectionChanged(token); });
            }
        }
        saveActions_.ColumnSpacing(presenter_controls::kSettingControlGap);
        saveActions_.HorizontalAlignment(x::HorizontalAlignment::Right);
        saveActions_.MaxWidth(520);
        saveBody_.Children().Append(saveActions_);
        for (auto [command, key] : {std::pair{ThemeLibraryCommand::Update, "themeLibrary.saveTo"}, {ThemeLibraryCommand::SaveAs, "themeLibrary.create"}})
        {
            c::Button button; button.HorizontalAlignment(x::HorizontalAlignment::Stretch);
            saveActions_.Children().Append(button);
            const auto token = button.Click([this, command](const auto&, const auto&) { Run(command); });
            revoke_.push_back([button, token] { button.Click(token); });
            saveButtons_.push_back({command, key, button});
        }
        cancel_.HorizontalAlignment(x::HorizontalAlignment::Stretch); saveActions_.Children().Append(cancel_);
        const auto cancelToken = cancel_.Click([this](const auto&, const auto&) {
            if (EditingBound() && boundCancel_ && edit_.theme)
            {
                if (const auto saved = themes::Resolve(library_.themes, edit_.theme->id)) boundCancel_(*saved);
                return;
            }
            if (edit_.theme && themes::Find(library_.themes, edit_.theme->id)) Run(ThemeLibraryCommand::Apply, edit_.theme->id);
        });
        revoke_.push_back([control = cancel_, cancelToken] { control.Click(cancelToken); });
        saveFeedback_ = c::InfoBar{};
        saveFeedback_.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(saveFeedback_);
        saveBody_.Children().Append(saveFeedback_);
        LocalizeSaveFields();
        RefreshBindings();
        PatchBindings();
        PatchButtons();
    }

    void LocalizeSaveFields()
    {
        c::TextBlock cancelText; cancelText.Text(L("themeLibrary.cancelEdit"));
        cancelText.TextWrapping(x::TextWrapping::Wrap); cancel_.Content(cancelText);
        nameRow_.SetText(L("themeLibrary.name"));
        if (Global())
        {
            scopeRow_.SetText(L("themeLibrary.appliesTo"));
            constexpr const char* keys[] = {"themeLibrary.dock", "themeLibrary.statusBar", "themeLibrary.taskbar"};
            for (std::size_t i = 0; i < scopeChecks_.size(); ++i) scopeChecks_[i].Content(winrt::box_value(L(keys[i])));
            quickRow_.SetText(L("themeLibrary.quickPanel")); popupRow_.SetText(L("themeLibrary.popup"));
        }
    }

    bool Global() const { return themes::TargetKind(target_) == themes::Kind::Global; }
    bool Subscribed(std::string_view id) const
    {
        for (const auto& [item, origin] : library_.workshop) { (void)item; if (origin.ids.contains(std::string(id))) return true; }
        return false;
    }
    std::string OtherVersion(const themes::Theme& theme) const
    { return VersionCounterpart(library_, publishedUrls_, theme); }
    std::wstring L(std::string_view key) const { return localize_ ? localize_(key) : std::wstring{}; }
    const themes::Theme* Selected() const
    {
        if (transfer_) return nullptr;
        const auto index = choice_.SelectedIndex() - modeCount_;
        return index >= 0 && static_cast<std::size_t>(index) < choices_.size() ? &choices_[index] : nullptr;
    }
    std::wstring ScopeLabel(unsigned scope) const
    {
        if (themes::FullScope(scope)) return L("themeLibrary.global");
        std::wstring label;
        for (auto [bit, key] : {std::pair{themes::Dock, "themeLibrary.dock"}, {themes::StatusBar, "themeLibrary.statusBar"}, {themes::Taskbar, "themeLibrary.taskbar"}})
            if (scope & bit) { if (!label.empty()) label += L" + "; label += L(key); }
        return label;
    }
    std::wstring Label(const themes::Theme& theme) const
    {
        if (!themes::Builtin(theme.id))
        {
            std::wstring label(winrt::to_hstring(theme.name).c_str());
            if (transfer_) label += L" · " + (theme.kind == themes::Kind::Global ? ScopeLabel(theme.scopes) :
                L(theme.kind == themes::Kind::Icon ? "themeLibrary.icon" : theme.kind == themes::Kind::QuickPanel ? "themeLibrary.quickPanel" : "themeLibrary.popup"));
            return label;
        }
        static const std::map<std::string, const char*> keys = {{"dark", "app.settings.dark"}, {"light", "app.settings.light"},
            {"glass-dark", "app.settings.dark_glass"}, {"glass-light", "app.settings.light_glass"},
            {"glass-transparent", "app.settings.transparent_glass"}, {"acrylic-dark", "app.settings.dark_acrylic"},
            {"acrylic-light", "app.settings.light_acrylic"}};
        const auto found = keys.find(theme.name);
        return found == keys.end() ? std::wstring(winrt::to_hstring(theme.name).c_str()) : L(found->second);
    }
    static std::string Binding(const c::ComboBox& combo, const std::vector<themes::Theme>& choices)
    {
        const auto index = combo.SelectedIndex();
        return index > 0 && static_cast<std::size_t>(index) <= choices.size() ? choices[index - 1].id : std::string{};
    }
    static void SelectBinding(const c::ComboBox& combo, const std::vector<themes::Theme>& choices, const std::string& id)
    {
        int index = id.empty() ? 0 : -1;
        for (std::size_t i = 0; i < choices.size(); ++i) if (choices[i].id == id) index = static_cast<int>(i + 1);
        if (combo.SelectedIndex() != index) combo.SelectedIndex(index);
    }
    // Keep the native presets and unchanged boxed labels in place. Replacing a
    // selected item clears WinUI's selection even if its text did not change.
    static void SetLabel(const c::ComboBox& combo, unsigned index, const std::wstring& label)
    {
        const auto items = combo.Items();
        if (index >= items.Size()) items.Append(winrt::box_value(label));
        else if (winrt::unbox_value_or<winrt::hstring>(items.GetAt(index), winrt::hstring{}) != label)
            items.SetAt(index, winrt::box_value(label));
    }
    void RefreshChoices(std::string preferred = {})
    {
        if (!transfer_ && !editing_)
        {
            const auto reference = library_.references.find(target_);
            if (nativeIndex_ == customIndex_ && current_ && reference != library_.references.end() && !reference->second.id.empty())
            {
                const auto saved = themes::Resolve(reference->second.snapshot, reference->second.id);
                if (saved && (saved->kind == themes::Kind::Icon ? themes::SameIconTheme(saved->icon, current_->icon) :
                    themes::AppliedAppearanceMatches(saved->appearance, current_->appearance)) &&
                    (saved->kind != themes::Kind::QuickPanel || (saved->layout == current_->layout && saved->colors == current_->colors)))
                    preferred = saved->id;
            }
        }
        choices_.clear();
        if (transfer_)
        {
            choices_ = ManagementEntries(library_, publishedUrls_, managementVersions_, filter_);
        }
        else
        {
            choices_ = themes::Choices(library_, themes::TargetKind(target_), target_ == "global" ? 0 : themes::TargetScope(target_));
            std::erase_if(choices_, [this](auto const& theme) {
                return themes::Builtin(theme.id) || (target_ == "global" && theme.kind == themes::Kind::Global && !themes::FullScope(theme.scopes));
            });
            choices_ = CollapseVersionChoices(library_, publishedUrls_, choices_, preferred);
        }
        syncing_ = true;
        if (transfer_) ClearEntries();
        int selected = transfer_ ? (choices_.empty() ? -1 : 0) : nativeIndex_;
        for (std::size_t i = 0; i < choices_.size(); ++i)
        {
            if (transfer_) entries_.Children().Append(Entry(choices_[i]));
            else SetLabel(choice_, static_cast<unsigned>(modeCount_ + i), Label(choices_[i]));
            if (choices_[i].id == preferred) selected = static_cast<int>(i) + (transfer_ ? 0 : modeCount_);
        }
        if (!transfer_)
        {
            const auto items = choice_.Items();
            while (items.Size() > modeCount_ + choices_.size()) items.RemoveAtEnd();
            if (choice_.SelectedIndex() != selected) choice_.SelectedIndex(selected);
        }
        if (transfer_) empty_.Visibility(choices_.empty() ? x::Visibility::Visible : x::Visibility::Collapsed);
        RefreshBindings();
        syncing_ = false; PatchButtons(); PatchBindings();
    }
    void RefreshBindings()
    {
        if (!quick_) return;
        const bool previous = syncing_;
        syncing_ = true;
        const auto quick = Binding(quick_, quickChoices_), popup = Binding(popup_, popupChoices_);
        const bool quickUnset = quick_.SelectedIndex() < 0, popupUnset = popup_.SelectedIndex() < 0;
        const auto quickSource = BoundSource(themes::Kind::QuickPanel), popupSource = BoundSource(themes::Kind::Popup);
        quickChoices_ = CollapseVersionChoices(library_, publishedUrls_, themes::Choices(library_, themes::Kind::QuickPanel),
            quick.empty() && quickSource.theme ? quickSource.theme->id : quick);
        popupChoices_ = CollapseVersionChoices(library_, publishedUrls_, themes::Choices(library_, themes::Kind::Popup),
            popup.empty() && popupSource.theme ? popupSource.theme->id : popup);
        const auto fill = [this](auto combo, auto const& choices, const char* key, const auto& binding, bool unset) {
            unsigned index = 0;
            SetLabel(combo, index++, L(key));
            for (auto const& theme : choices) SetLabel(combo, index++, Label(theme));
            const auto items = combo.Items();
            while (items.Size() > index) items.RemoveAtEnd();
            if (unset)
            {
                if (combo.SelectedIndex() != -1) combo.SelectedIndex(-1);
            }
            else SelectBinding(combo, choices, binding);
        };
        fill(quick_, quickChoices_, "themeLibrary.currentQuick", quick, quickUnset);
        fill(popup_, popupChoices_, "themeLibrary.currentPopup", popup, popupUnset);
        syncing_ = previous;
    }
    void LoadDraft()
    {
        EnsureSaveFields();
        const auto selected = edit_.theme ? &*edit_.theme : nullptr;
        if (!selected)
        {
            name_.Text(L"");
            if (!quick_) return;
            for (auto check : scopeChecks_) check.IsChecked(true);
            quick_.SelectedIndex(-1); popup_.SelectedIndex(-1); PatchBindings(); return;
        }
        name_.Text(winrt::to_hstring(selected->name));
        if (!Global()) return;
        for (std::size_t i = 0; i < scopeChecks_.size(); ++i) scopeChecks_[i].IsChecked((selected->scopes & (themes::Dock << i)) != 0);
        SelectBinding(quick_, quickChoices_, selected->quickPanel); SelectBinding(popup_, popupChoices_, selected->popup);
        PatchBindings();
    }
    unsigned Scopes() const
    {
        unsigned scopes = 0;
        for (std::size_t i = 0; i < scopeChecks_.size(); ++i)
            if (const auto check = scopeChecks_[i].IsChecked(); check && check.Value()) scopes |= themes::Dock << i;
        return scopes;
    }
    void PatchBindings()
    {
        if (!quick_) return;
        const bool required = themes::FullScope(Scopes());
        quickRow_.root.Visibility(required ? x::Visibility::Visible : x::Visibility::Collapsed);
        popupRow_.root.Visibility(quickRow_.root.Visibility());
    }
    void PatchButtons()
    {
        if (transfer_) filterChoice_.IsEnabled(!busy_);
        else
        {
            const bool visible = CustomSelected();
            if (visible && !customVisible_) CollapseCustom();
            customVisible_ = visible;
            const auto visibility = visible ? x::Visibility::Visible : x::Visibility::Collapsed;
            saveRoot_.Visibility(authoringEnabled_ ? visibility : x::Visibility::Collapsed);
            const auto contentVisibility = CustomSelected() ||
                (inheritedCustom_ && !Selected() && choice_.SelectedIndex() == 0)
                ? x::Visibility::Visible : x::Visibility::Collapsed;
            for (auto content : customContent_) content.Visibility(contentVisibility);
            saveTitle_.Text(L(edit_.theme ? "themeLibrary.edit" : "themeLibrary.save"));
        }
        const auto selected = Selected();
        const bool custom = selected && !themes::Builtin(selected->id);
        const auto editSource = SelectionEditSource(library_, selected, followSource_, choice_.SelectedIndex() == 0 && !Global());
        editButton_.Visibility(editSource.theme ? x::Visibility::Visible : x::Visibility::Collapsed);
        editButton_.IsEnabled(!busy_);
        for (auto& button : buttons_)
        {
            const bool independent = button.command == ThemeLibraryCommand::OpenWorkshop || button.command == ThemeLibraryCommand::Import || button.command == ThemeLibraryCommand::SyncSubscriptions ||
                (button.command == ThemeLibraryCommand::Preview && (target_ == "dock" || target_ == "taskbar"));
            button.control.IsEnabled(!busy_ && (independent || (button.command == ThemeLibraryCommand::Remove ? custom : selected != nullptr)));
            if (button.command == ThemeLibraryCommand::Share || button.command == ThemeLibraryCommand::SyncSubscriptions)
                button.control.Visibility(sharing_ ? x::Visibility::Visible : x::Visibility::Collapsed);
            if (button.command == ThemeLibraryCommand::OpenWorkshop)
            {
                button.control.Visibility(workshop_ ? x::Visibility::Visible : x::Visibility::Collapsed);
                button.control.IsEnabled(!busy_ && workshop_);
            }
        }
        if (transfer_)
        {
            int visible = 0;
            for (std::uint32_t index = 0; index < commands_.Children().Size(); ++index)
            {
                const bool shown = commands_.Children().GetAt(index).Visibility() == x::Visibility::Visible;
                commands_.ColumnDefinitions().GetAt(index).Width(shown ? x::GridLength{1, x::GridUnitType::Star} : x::GridLength{0, x::GridUnitType::Pixel});
                if (shown) ++visible;
            }
            if (std::isfinite(commands_.Width())) commands_.Width(144.0 * visible);
        }
        for (auto& button : cardCommands_)
        {
            button.control.IsEnabled(!busy_ && themes::Find(library_.themes, button.id));
            if (button.command == ThemeLibraryCommand::Share || button.command == ThemeLibraryCommand::BindWorkshop)
                button.control.Visibility(sharing_ && !Subscribed(button.id) ? x::Visibility::Visible : x::Visibility::Collapsed);
            if (button.command == ThemeLibraryCommand::UnbindWorkshop)
                button.control.Visibility(publishedUrls_.contains(button.id) && !Subscribed(button.id) ? x::Visibility::Visible : x::Visibility::Collapsed);
        }
        if (!saveActions_) return;
        cancel_.Visibility(edit_.theme && themes::Find(library_.themes, edit_.theme->id) ? x::Visibility::Visible : x::Visibility::Collapsed);
        cancel_.IsEnabled(!busy_);
        for (auto& button : saveButtons_)
        {
            const bool update = button.command == ThemeLibraryCommand::Update;
            button.control.Visibility(!update || edit_.CanUpdate(library_) ? x::Visibility::Visible : x::Visibility::Collapsed);
            auto label = L(button.key);
            if (update && edit_.theme)
            {
                const auto position = label.find(L"{name}");
                if (position != std::wstring::npos) label.replace(position, 6, std::wstring(winrt::to_hstring(edit_.theme->name).c_str()));
            }
            auto text = button.control.Content().try_as<c::TextBlock>();
            if (!text)
            {
                text = c::TextBlock{};
                text.TextWrapping(x::TextWrapping::Wrap);
                button.control.Content(text);
            }
            if (text.Text() != label) text.Text(label);
            button.control.IsEnabled(!busy_ && (!update || edit_.CanUpdate(library_)));
        }
        ArrangeSaveActions();
    }
    void ArrangeSaveActions()
    {
        // Keep save/update/cancel as one command group. Hidden actions do
        // not retain a column, and long theme names wrap inside the group.
        const auto columns = saveActions_.ColumnDefinitions();
        int columnIndex = 0;
        for (auto const& child : saveActions_.Children())
        {
            if (child.Visibility() != x::Visibility::Visible) continue;
            if (columns.Size() <= static_cast<unsigned>(columnIndex))
            {
                c::ColumnDefinition column;
                column.Width(x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star));
                columns.Append(column);
            }
            const auto element = child.as<x::FrameworkElement>();
            if (c::Grid::GetColumn(element) != columnIndex) c::Grid::SetColumn(element, columnIndex);
            ++columnIndex;
        }
        while (columns.Size() > static_cast<unsigned>(columnIndex)) columns.RemoveAtEnd();
        saveActions_.MaxWidth(180.0 * std::max(1, columnIndex));
    }
    void CollapseCustom()
    {
        AppearanceSections::CollapseWithin(saveRoot_);
        for (auto content : customContent_) AppearanceSections::CollapseWithin(content);
    }
    static void SetButtonText(const c::Button& button, const std::wstring& value)
    {
        c::TextBlock text; text.Text(value); text.TextWrapping(x::TextWrapping::Wrap);
        text.TextAlignment(x::TextAlignment::Center); button.Content(text);
    }
    static c::Button CenteredButton()
    {
        c::Button button; button.MinHeight(32);
        button.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        button.VerticalAlignment(x::VerticalAlignment::Stretch);
        button.HorizontalContentAlignment(x::HorizontalAlignment::Center);
        button.VerticalContentAlignment(x::VerticalAlignment::Center);
        return button;
    }
    x::UIElement Entry(const themes::Theme& theme)
    {
        c::StackPanel entry; entry.Spacing(4); entry.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        const auto line = [&](std::wstring text, bool title = false) {
            c::TextBlock label; label.Text(text); label.TextWrapping(x::TextWrapping::Wrap);
            if (title) label.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold()); else { label.FontSize(12); label.Opacity(.8); }
            entry.Children().Append(label);
        };
        line(std::wstring(winrt::to_hstring(theme.name).c_str()), true);
        auto tags = theme.kind == themes::Kind::Global ? ScopeLabel(theme.scopes) :
            L(theme.kind == themes::Kind::Icon ? "themeLibrary.icon" : theme.kind == themes::Kind::QuickPanel ? "themeLibrary.quickPanel" : "themeLibrary.popup");
        if (theme.kind == themes::Kind::Global && themes::FullScope(theme.scopes))
            tags += L" · " + L("themeLibrary.dock") + L" · " + L("themeLibrary.statusBar") + L" · " + L("themeLibrary.taskbar");
        bool installed = false;
        for (const auto& [item, origin] : library_.workshop) { (void)item; if (origin.ids.contains(theme.id)) installed = true; }
        c::ComboBox version{nullptr};
        if (const auto other = OtherVersion(theme); !other.empty())
        {
            const auto counterpart = themes::Find(library_.themes, other);
            if (counterpart && OtherVersion(*counterpart) == theme.id)
            {
                version = c::ComboBox{};
                version.VerticalAlignment(x::VerticalAlignment::Center);
                version.Items().Append(winrt::box_value(L("themeLibrary.localVersion")));
                version.Items().Append(winrt::box_value(L("themeLibrary.subscribedVersion")));
                version.SelectedIndex(installed ? 1 : 0);
                const auto local = installed ? other : theme.id, remote = installed ? theme.id : other;
                const auto token = version.SelectionChanged([this, version, local, remote](const auto&, const auto&) {
                    if (syncing_ || busy_ || closed_) return;
                    const auto index = version.SelectedIndex();
                    if (index < 0) return;
                    const auto desired = index == 0 ? local : remote;
                    managementVersions_[local] = desired;
                    // replacement makes this a conditional source switch. The
                    // host rechecks fresh settings and never applies an idle card.
                    Run(ThemeLibraryCommand::Apply, desired, index == 0 ? remote : local);
                });
                cardRevoke_.push_back([version, token] { version.SelectionChanged(token); });
            }
        }
        line(tags + L" · " + L(installed ? "themeLibrary.installedSource" : "themeLibrary.localSource"));
        for (auto [id, key] : {std::pair{theme.quickPanel, "themeLibrary.quickPanel"}, {theme.popup, "themeLibrary.popup"}})
            if (!id.empty()) if (auto child = themes::Resolve(library_.themes, id)) line(L(key) + L"：" + std::wstring(winrt::to_hstring(child->name).c_str()));
        c::MenuFlyout actions;
        auto preview = CenteredButton(); preview.MinWidth(72);
        auto more = CenteredButton(); more.Width(32); more.Padding({0, 0, 0, 0});
        c::FontIcon moreIcon; moreIcon.Glyph(L"\xE712"); moreIcon.FontSize(16); more.Content(moreIcon);
        more.Flyout(actions);
        x::Automation::AutomationProperties::SetName(more, L("app.menu.more_options"));
        if (const auto found = publishedUrls_.find(theme.id); found != publishedUrls_.end())
        {
            c::MenuFlyoutItem link; link.Text(L("themeLibrary.workshopPage"));
            const auto url = found->second;
            const auto token = link.Click([this, url](const auto&, const auto&) {
                if (!closed_) (void)winrt::Windows::System::Launcher::LaunchUriAsync(winrt::Windows::Foundation::Uri(winrt::to_hstring(url)));
            });
            actions.Items().Append(link);
            cardRevoke_.push_back([link, token] { link.Click(token); });
        }
        for (auto [command, key] : {std::pair{ThemeLibraryCommand::Preview, "themeLibrary.preview"},
            {ThemeLibraryCommand::Export, "themeLibrary.export"}, {ThemeLibraryCommand::Share, "themeLibrary.share"},
            {ThemeLibraryCommand::ChooseCover, "themeLibrary.chooseCover"}, {ThemeLibraryCommand::ChooseBackground, "themeLibrary.chooseBackground"},
            {ThemeLibraryCommand::Regenerate, "themeLibrary.regenerate"},
            {ThemeLibraryCommand::CopyLocal, "themeLibrary.copyLocal"}, {ThemeLibraryCommand::BindWorkshop, "themeLibrary.bindWorkshop"},
            {ThemeLibraryCommand::UnbindWorkshop, "themeLibrary.unbindWorkshop"},
            {ThemeLibraryCommand::Remove, "themeLibrary.remove"}})
        {
            const auto id = theme.id;
            const auto connect = [this, command, id](const auto& button) {
              const auto token = button.Click([this, command, id](const auto&, const auto&) {
                if (command == ThemeLibraryCommand::Remove) ConfirmRemove(id);
                else if (command == ThemeLibraryCommand::Share) ConfirmShare(id);
                else if (command == ThemeLibraryCommand::BindWorkshop) ConfirmBind(id);
                else if (command == ThemeLibraryCommand::UnbindWorkshop) ConfirmUnbind(id);
                else Run(command, id);
              });
              cardRevoke_.push_back([button, token] { button.Click(token); });
              cardCommands_.push_back({command, id, button});
            };
            if (command == ThemeLibraryCommand::Preview) { SetButtonText(preview, L(key)); connect(preview); }
            else { c::MenuFlyoutItem button; button.Text(L(key)); actions.Items().Append(button); connect(button); }
        }
        c::Grid operations; operations.ColumnSpacing(8);
        operations.HorizontalAlignment(x::HorizontalAlignment::Right);
        for (double width : {144.0, 88.0, 32.0})
        {
            c::ColumnDefinition column; column.Width({width, x::GridUnitType::Pixel}); operations.ColumnDefinitions().Append(column);
        }
        if (version) { version.MinHeight(32); version.HorizontalAlignment(x::HorizontalAlignment::Stretch); operations.Children().Append(version); }
        c::Grid::SetColumn(preview, 1); operations.Children().Append(preview);
        c::Grid::SetColumn(more, 2); operations.Children().Append(more);
        c::Grid row; row.ColumnSpacing(16);
        c::ColumnDefinition information, operationsColumn; operationsColumn.Width(x::GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(information); row.ColumnDefinitions().Append(operationsColumn);
        for (int i = 0; i < 2; ++i)
        {
            c::RowDefinition definition; definition.Height(x::GridLengthHelper::Auto()); row.RowDefinitions().Append(definition);
        }
        entry.VerticalAlignment(x::VerticalAlignment::Center);
        operations.VerticalAlignment(x::VerticalAlignment::Center);
        c::Grid::SetColumn(operations, 1);
        row.Children().Append(entry); row.Children().Append(operations);
        // Keep the same action columns when they move below the description.
        const auto weakOperationsColumn = winrt::make_weak(operationsColumn);
        const auto weakOperations = winrt::make_weak(operations);
        const auto layoutToken = row.SizeChanged([weakOperationsColumn, weakOperations](const auto& sender, const x::SizeChangedEventArgs& args) {
            const auto grid = sender.template try_as<c::Grid>();
            const auto column = weakOperationsColumn.get();
            const auto controls = weakOperations.get();
            if (!grid || !column || !controls) return;
            // Library rows include version selection and action buttons; this
            // content budget is independent of the compact setting-row policy.
            constexpr double kLibraryRowInlineWidth = 700.0;
            const bool stacked = args.NewSize().Width < kLibraryRowInlineWidth;
            column.Width(stacked ? x::GridLengthHelper::FromValueAndType(0, x::GridUnitType::Pixel) : x::GridLengthHelper::Auto());
            grid.ColumnSpacing(stacked ? 0 : 16); grid.RowSpacing(stacked ? 12 : 0);
            c::Grid::SetColumn(controls, stacked ? 0 : 1); c::Grid::SetRow(controls, stacked ? 1 : 0);
            c::Grid::SetColumnSpan(controls, stacked ? 2 : 1);
        });
        cardRevoke_.push_back([row, layoutToken] { row.SizeChanged(layoutToken); });
        c::Border card; if (cardStyle_) card.Style(cardStyle_); card.Child(row);
        return card;
    }
    void ClearEntries()
    {
        for (auto& revoke : cardRevoke_) revoke();
        cardRevoke_.clear(); cardCommands_.clear(); entries_.Children().Clear();
    }
    void AddCommand(ThemeLibraryCommand command, const char* key)
    {
        auto button = CenteredButton(); SetButtonText(button, L(key));
        c::ColumnDefinition column; commands_.ColumnDefinitions().Append(column);
        c::Grid::SetColumn(button, static_cast<int>(commands_.Children().Size())); commands_.Children().Append(button);
        const auto token = button.Click([this, command](const auto&, const auto&) {
            if (command == ThemeLibraryCommand::OpenWorkshop)
            {
                if (!closed_ && !busy_ && workshop_)
                    (void)winrt::Windows::System::Launcher::LaunchUriAsync(winrt::Windows::Foundation::Uri(
                        L"https://steamcommunity.com/workshop/browse/?appid=5080330&browsesort=trend&section=readytouseitems&requiredtags%5B0%5D=Theme"));
                return;
            }
            Run(command);
        });
        revoke_.push_back([button, token] { button.Click(token); }); buttons_.push_back({command, key, button});
    }
    void Feedback(const ThemeLibraryResult& result, bool save = false)
    {
        auto feedback = save ? saveFeedback_ : feedback_;
        if (result.succeeded && result.message.empty())
        {
            feedback.IsOpen(false);
            // The inline control surface wraps the bar; a cleared feedback must
            // also collapse that surface or it keeps a zero-height gap open.
            if (!save && !transfer_) root_.Visibility(x::Visibility::Collapsed);
            return;
        }
        feedback.Severity(result.succeeded ? c::InfoBarSeverity::Warning : c::InfoBarSeverity::Error);
        feedback.Message(result.message); feedback.IsOpen(!result.message.empty());
        if (!save && !transfer_)
            root_.Visibility(feedback.IsOpen() ? x::Visibility::Visible : x::Visibility::Collapsed);
    }
    winrt::fire_and_forget ConfirmRemove(std::string themeId)
    {
        const auto selected = themes::Find(library_.themes, themeId);
        if (!selected || themes::Builtin(selected->id) || busy_ || !generation_ || !root_.XamlRoot()) co_return;
        const auto id = selected->id; const auto generation = generation_; auto alive = alive_;
        c::ContentDialog dialog; dialog.XamlRoot(root_.XamlRoot()); dialog.Title(winrt::box_value(L("themeLibrary.remove")));
        dialog.PrimaryButtonText(L("themeLibrary.remove")); dialog.CloseButtonText(L("themeLibrary.cancel"));
        dialog.DefaultButton(c::ContentDialogButton::Close);
        c::StackPanel body; body.Spacing(12); c::TextBlock hint;
        hint.Text(Label(*selected) + L"\n" + L("themeLibrary.removeHint")); hint.TextWrapping(x::TextWrapping::Wrap); body.Children().Append(hint);
        c::ComboBox replacement; replacement.Header(winrt::box_value(L("themeLibrary.replacement")));
        replacement.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        replacement.Items().Append(winrt::box_value(L("themeLibrary.preserve")));
        std::vector<themes::Theme> choices;
        for (auto const& theme : themes::Choices(library_, selected->kind))
            if (theme.id != id && (theme.kind != themes::Kind::Global || (theme.scopes & selected->scopes) == selected->scopes))
            { choices.push_back(theme); replacement.Items().Append(winrt::box_value(Label(theme))); }
        replacement.SelectedIndex(0); body.Children().Append(replacement); dialog.Content(body);
        c::ContentDialogResult result = c::ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); }
        catch (const winrt::hresult_error&)
        {
            if (alive->load() && generation == generation_) Feedback({false, {}, {}, L("themeLibrary.operationFailed")});
            co_return;
        }
        if (!alive->load() || generation != generation_ || result != c::ContentDialogResult::Primary) co_return;
        Run(ThemeLibraryCommand::Remove, id, Binding(replacement, choices));
    }
    winrt::fire_and_forget ConfirmBind(std::string id)
    {
        if (closed_ || busy_ || !sharing_ || Subscribed(id)) co_return;
        const auto selected = themes::Find(library_.themes, id);
        if (!selected || !root_.XamlRoot()) co_return;
        const auto alive = alive_; const auto generation = generation_;
        c::ContentDialog dialog; dialog.XamlRoot(root_.XamlRoot()); dialog.Title(winrt::box_value(L("themeLibrary.bindWorkshop")));
        dialog.PrimaryButtonText(L("themeLibrary.bindWorkshop")); dialog.CloseButtonText(L("settings.dialog.cancel"));
        dialog.DefaultButton(c::ContentDialogButton::Close);
        c::StackPanel body; body.Spacing(12); c::TextBlock hint;
        hint.Text(Label(*selected) + L"\n" + L("themeLibrary.bindHint")); hint.TextWrapping(x::TextWrapping::Wrap);
        c::TextBox input; body.Children().Append(hint); body.Children().Append(input); dialog.Content(body);
        busy_ = true; PatchButtons(); c::ContentDialogResult result = c::ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); } catch (...) { if (!alive->load()) co_return; }
        if (!alive->load()) co_return;
        busy_ = false; PatchButtons();
        if (generation != generation_ || result != c::ContentDialogResult::Primary) co_return;
        std::string item = winrt::to_string(input.Text());
        constexpr std::string_view prefix = "https://steamcommunity.com/sharedfiles/filedetails/?id=";
        if (item.starts_with(prefix)) item.erase(0, prefix.size());
        Run(ThemeLibraryCommand::BindWorkshop, id, item);
    }
    winrt::fire_and_forget ConfirmUnbind(std::string id)
    {
        if (closed_ || busy_ || Subscribed(id) || !publishedUrls_.contains(id) || !root_.XamlRoot()) co_return;
        const auto selected = themes::Find(library_.themes, id);
        if (!selected) co_return;
        const auto alive = alive_; const auto generation = generation_;
        c::ContentDialog dialog; dialog.XamlRoot(root_.XamlRoot()); dialog.Title(winrt::box_value(L("themeLibrary.unbindWorkshop")));
        dialog.PrimaryButtonText(L("themeLibrary.unbindWorkshop")); dialog.CloseButtonText(L("settings.dialog.cancel"));
        dialog.DefaultButton(c::ContentDialogButton::Close);
        c::TextBlock hint; hint.Text(Label(*selected) + L"\n" + L("themeLibrary.unbindHint")); hint.TextWrapping(x::TextWrapping::Wrap); dialog.Content(hint);
        busy_ = true; PatchButtons(); c::ContentDialogResult result = c::ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); }
        catch (const winrt::hresult_error&) { if (alive->load() && generation == generation_) Feedback({false, {}, {}, L("themeLibrary.operationFailed")}); }
        if (!alive->load()) co_return;
        busy_ = false; PatchButtons();
        if (generation == generation_ && result == c::ContentDialogResult::Primary) Run(ThemeLibraryCommand::UnbindWorkshop, id);
    }
    winrt::fire_and_forget ConfirmShare(std::string id)
    {
        const auto selected = themes::Resolve(library_.themes, id);
        if (!selected || busy_ || !sharing_ || !generation_ || !root_.XamlRoot()) co_return;
        const auto required = themes::tags::Applicable(*selected);
        const auto generation = generation_; auto alive = alive_;
        c::ContentDialog dialog; dialog.XamlRoot(root_.XamlRoot()); dialog.Title(winrt::box_value(L("themeLibrary.share")));
        dialog.PrimaryButtonText(L("themeLibrary.prepareShare")); dialog.CloseButtonText(L("themeLibrary.cancel"));
        dialog.DefaultButton(c::ContentDialogButton::Close);
        c::StackPanel body; body.Spacing(12);
        const auto text = [&](std::wstring value) { c::TextBlock label; label.Text(value); label.TextWrapping(x::TextWrapping::Wrap); body.Children().Append(label); };
        text(Label(*selected)); text(L("themeLibrary.tagsRequired"));
        std::vector<c::CheckBox> checks;
        for (const auto& tag : required)
        {
            const auto category = std::find_if(themes::tags::Categories.begin(), themes::tags::Categories.end(),
                [&](const auto& item) { return item.value == tag; });
            c::CheckBox check; check.Content(winrt::box_value(L(category->label))); check.IsChecked(true);
            body.Children().Append(check); checks.push_back(check);
        }
        const auto validate = [dialog, checks] { dialog.IsPrimaryButtonEnabled(!checks.empty() &&
            std::all_of(checks.begin(), checks.end(), [](auto check) { const auto value = check.IsChecked(); return value && value.Value(); })); };
        std::vector<std::function<void()>> revokers;
        for (auto check : checks)
        {
            const auto checked = check.Checked([validate](const auto&, const auto&) { validate(); });
            const auto unchecked = check.Unchecked([validate](const auto&, const auto&) { validate(); });
            revokers.push_back([check, checked, unchecked] { check.Checked(checked); check.Unchecked(unchecked); });
        }
        c::ComboBox cover; cover.Header(winrt::box_value(L("themeLibrary.coverSource")));
        cover.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        cover.Items().Append(winrt::box_value(L("themeLibrary.generateCover")));
        cover.Items().Append(winrt::box_value(L("themeLibrary.chooseCover"))); cover.SelectedIndex(0); body.Children().Append(cover);
        c::ComboBox background; background.Header(winrt::box_value(L("themeLibrary.backgroundSource")));
        background.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        background.Items().Append(winrt::box_value(L("themeLibrary.generateBackground")));
        background.Items().Append(winrt::box_value(L("themeLibrary.chooseBackground")));
        background.SelectedIndex(0); body.Children().Append(background);
        if (const auto found = publishedUrls_.find(id); found != publishedUrls_.end()) text(L("themeLibrary.publishUpdate") + L"\n" + std::wstring(winrt::to_hstring(found->second)));
        dialog.Content(body); validate(); busy_ = true; PatchButtons();
        c::ContentDialogResult result = c::ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); }
        catch (const winrt::hresult_error&) { if (alive->load() && generation == generation_) Feedback({false, {}, {}, L("themeLibrary.operationFailed")}); }
        for (auto& revoke : revokers) revoke();
        if (!alive->load()) co_return;
        busy_ = false; PatchButtons();
        if (generation != generation_ || result != c::ContentDialogResult::Primary) co_return;
        Run(ThemeLibraryCommand::Share, id, {}, required, cover.SelectedIndex() == 1, background.SelectedIndex() == 1);
    }
    void Run(ThemeLibraryCommand command, std::string id = {}, std::string replacement = {},
        std::vector<std::string> tags = {}, bool chooseCover = false, bool chooseBackground = false)
    {
        if (closed_ || busy_ || !action_ || !generation_ || !flush_ || !flush_())
        { if (!closed_ && command == ThemeLibraryCommand::Apply) RefreshChoices(); return; }
        const bool save = command == ThemeLibraryCommand::SaveAs || command == ThemeLibraryCommand::Update;
        const bool bound = EditingBound();
        ThemeLibraryRequest request; request.command = command; request.target = target_; request.replacement = std::move(replacement);
        request.tags = std::move(tags); request.chooseCover = chooseCover; request.chooseBackground = chooseBackground;
        request.activateScenario = command == ThemeLibraryCommand::Apply && noOverrideIndex_ >= 0;
        const auto selected = Selected(); request.id = id.empty() && selected ? selected->id : std::move(id);
        if (transfer_ && command == ThemeLibraryCommand::Apply)
            if (const auto applied = themes::Find(library_.themes, request.id))
                request.target = applied->kind == themes::Kind::Icon ? "icon" : applied->kind == themes::Kind::QuickPanel ? "quickPanel" : applied->kind == themes::Kind::Popup ? "popup" : "global";
        if (save)
        {
            if (!CustomSelected()) return;
            if (command == ThemeLibraryCommand::Update)
            {
                if (!edit_.CanUpdate(library_)) return;
                request.id = edit_.theme->id;
            }
            else request.id.clear();
            constexpr auto whitespace = L" \t\r\n\v\f\u0085\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000";
            std::wstring name(name_.Text().c_str()); const auto first = name.find_first_not_of(whitespace);
            const auto last = name.find_last_not_of(whitespace);
            if (first == std::wstring::npos) { Feedback({false, {}, {}, L("themeLibrary.nameRequired")}, true); return; }
            request.name = winrt::to_string(name.substr(first, last - first + 1));
            if (Global())
            {
                request.scopes = Scopes();
                if (!request.scopes) { Feedback({false, {}, {}, L("themeLibrary.scopesRequired")}, true); return; }
                if (themes::FullScope(request.scopes) && (quick_.SelectedIndex() < 0 || popup_.SelectedIndex() < 0))
                { Feedback({false, {}, {}, L("themeLibrary.bindingRequired")}, true); return; }
                if (themes::FullScope(request.scopes))
                {
                    request.quickPanel = Binding(quick_, quickChoices_); request.popup = Binding(popup_, popupChoices_);
                    const auto quickSource = BoundSource(themes::Kind::QuickPanel), popupSource = BoundSource(themes::Kind::Popup);
                    if (quickSource.theme) request.quickSourceId = quickSource.theme->id;
                    if (popupSource.theme) request.popupSourceId = popupSource.theme->id;
                }
            }
        }
        const bool async = command == ThemeLibraryCommand::Preview || command == ThemeLibraryCommand::Share ||
            command == ThemeLibraryCommand::ChooseCover || command == ThemeLibraryCommand::ChooseBackground ||
            command == ThemeLibraryCommand::Regenerate || command == ThemeLibraryCommand::SyncSubscriptions ||
            command == ThemeLibraryCommand::BindWorkshop || command == ThemeLibraryCommand::UnbindWorkshop;
        if (async)
        {
            if (!async_) return;
            busy_ = true; PatchButtons(); const auto generation = generation_; auto alive = alive_;
            async_(generation, request, [this, alive, generation](ThemeLibraryResult result) {
                if (!alive->load()) return;
                busy_ = false; PatchButtons();
                if (generation != generation_) return;
                if (result.succeeded) { library_ = result.library; sharing_ = result.sharingAvailable; workshop_ = result.workshopAvailable; publishedUrls_ = result.publishedUrls; RefreshChoices(); if (changed_) changed_(); }
                Feedback(result);
            });
            return;
        }
        const auto result = action_(generation_, request);
        if (result.succeeded)
        {
            library_ = result.library; sharing_ = result.sharingAvailable; workshop_ = result.workshopAvailable; publishedUrls_ = result.publishedUrls;
            if (command == ThemeLibraryCommand::Apply &&
                (request.replacement.empty() || !result.updatedIds.empty()))
            {
                if (auto applied = themes::Resolve(library_.themes, request.id))
                {
                    current_ = *applied;
                    if (transfer_) if (const auto other = OtherVersion(*applied); !other.empty())
                        managementVersions_[Subscribed(applied->id) ? other : applied->id] = applied->id;
                }
                nativeIndex_ = customIndex_; edit_.Reset(); boundSources_.clear(); editing_ = false;
            }
            RefreshChoices();
            if (changed_) changed_();
            if (save && !result.savedId.empty())
            {
                const auto saved = themes::Resolve(library_.themes, result.savedId);
                if (bound && saved)
                {
                    edit_.theme = saved; edit_.snapshot[saved->id] = *saved;
                    if (boundSaved_) boundSaved_(*saved);
                    PatchButtons(); Feedback(result, true); return;
                }
                if (saved && (saved->kind != themes::Kind::Global ||
                    (target_ == "global" ? themes::FullScope(saved->scopes) : (saved->scopes & themes::TargetScope(target_)) != 0)))
                { Run(ThemeLibraryCommand::Apply, result.savedId); return; }
            }
        }
        else if (command == ThemeLibraryCommand::Apply) RefreshChoices();
        Feedback(result, save);
    }
};
}
namespace snowdesktop::winui { using ThemeLibraryControls = theme_controls::ThemeLibraryControls; }
