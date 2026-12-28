#include "pch.h"
#include "application_rules_editor.h"
#include "dock/dock_fullscreen_policy.h"
#include "settings/general_settings_types.h"
#include "settings_presenter_controls.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <algorithm>
#include <filesystem>
#include <shobjidl.h>
#include <utility>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using presenter_controls::SettingRow;

struct ApplicationRulesEditor::Impl
{
    struct Lifetime { bool alive = true; unsigned revision = 0; };
    struct RuleRow
    {
        SettingRow row;
        muxc::ComboBox policy{nullptr};
        muxc::Button remove;
        winrt::event_token policyToken{}, removeToken{};
    };

    Kind kind;
    Localize localize;
    Query query;
    Edit edit;
    DefaultEdit editDefault;
    std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>();
    bool active = false, editable = false, updating = false;
    DockFullscreenPolicy defaultPolicy = DockFullscreenPolicy::FullProtection;
    std::vector<DockFullscreenException> rules;
    std::vector<DockFullscreenApplication> runningApplications;
    std::vector<RuleRow> rows;
    SettingRow defaultRow, pickerRow, pathRow;
    muxc::ComboBox defaultCombo, running;
    muxc::Button browse, addPath;
    muxc::TextBox pathInput;
    muxc::InfoBar pathError;
    muxc::Expander expander{nullptr};
    muxc::TextBlock title;
    muxc::StackPanel list;
    winrt::event_token defaultToken{}, openToken{}, selectToken{}, browseToken{}, pathToken{};

    Impl(Kind type, Localize text, Query runningQuery, Edit editRule, DefaultEdit setDefault)
        : kind(type), localize(std::move(text)), query(std::move(runningQuery)),
          edit(std::move(editRule)), editDefault(std::move(setDefault))
    {
        defaultCombo.MinWidth(156);
        defaultRow.Initialize(defaultCombo);
        defaultRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        pickerRow.Initialize(Pair(running, browse), 420);
        presenter_controls::StyleSettingsSubrow(pickerRow.root, true, 0);
        expander = mux::Markup::XamlReader::Load(
            LR"(<Expander xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource SubtleFillColorTransparentBrush}" HorizontalAlignment="Stretch" HorizontalContentAlignment="Stretch" />)")
            .as<muxc::Expander>();
        title.TextWrapping(mux::TextWrapping::Wrap);
        expander.Header(title);
        muxc::StackPanel management;
        management.Children().Append(pickerRow.root);
        if (kind != Kind::DockFullscreen)
        {
            pathRow.Initialize(Pair(pathInput, addPath), 420);
            presenter_controls::StyleSettingsSubrow(pathRow.root, false, 0);
            pathInput.MaxLength(32767);
            pathInput.PlaceholderText(L"D:\\Games\\Game.exe");
            pathError.Severity(muxc::InfoBarSeverity::Warning);
            management.Children().Append(pathRow.root);
            management.Children().Append(pathError);
        }
        management.Children().Append(list);
        expander.Content(management);
        expander.Padding({0});

        defaultToken = defaultCombo.SelectionChanged([this](const auto&, const auto&) {
            const int selection = defaultCombo.SelectedIndex();
            if (CanEdit() && selection >= 0 && editDefault)
                editDefault(dock_fullscreen::Normalize(selection));
        });
        openToken = running.DropDownOpened([this](const auto&, const auto&) {
            if (CanEdit()) FillRunning(query ? query() : std::vector<DockFullscreenApplication>{});
        });
        selectToken = running.SelectionChanged([this](const auto&, const auto&) {
            const int index = running.SelectedIndex();
            if (!CanEdit() || index <= 0 || static_cast<std::size_t>(index) > runningApplications.size())
                return;
            auto path = runningApplications[static_cast<std::size_t>(index - 1)].executable;
            running.SelectedIndex(0);
            Add(std::move(path));
        });
        browseToken = browse.Click([this](const auto&, const auto&) { if (CanEdit()) Browse(); });
        pathToken = addPath.Click([this](const auto&, const auto&) {
            if (CanEdit() && Add(std::wstring(pathInput.Text()))) pathInput.Text(L"");
        });
        RefreshText();
    }

    ~Impl()
    {
        lifetime->alive = false;
        defaultCombo.SelectionChanged(defaultToken);
        running.DropDownOpened(openToken);
        running.SelectionChanged(selectToken);
        browse.Click(browseToken);
        addPath.Click(pathToken);
        ClearRows();
    }

    static muxc::Grid Pair(const mux::FrameworkElement& first, const mux::FrameworkElement& second)
    {
        muxc::Grid grid;
        muxc::ColumnDefinition stretch, button;
        stretch.Width({1, mux::GridUnitType::Star});
        button.Width({1, mux::GridUnitType::Auto});
        grid.ColumnDefinitions().Append(stretch);
        grid.ColumnDefinitions().Append(button);
        grid.ColumnSpacing(8);
        first.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        second.VerticalAlignment(mux::VerticalAlignment::Center);
        grid.Children().Append(first);
        muxc::Grid::SetColumn(second, 1);
        grid.Children().Append(second);
        return grid;
    }

    std::wstring L(std::string_view key) const { return localize(key); }
    bool CanEdit() const { return active && editable && !updating; }
    std::wstring Heading() const
    {
        switch (kind)
        {
        case Kind::DockFullscreen: return L("settings.dock.fullscreenExceptionManage");
        case Kind::DockMaximized: return L("settings.dock.maximizedAppExceptions");
        case Kind::StatusBarMaximized: return L("statusBar.summonOnlyWhenMaximizedApps");
        case Kind::Games: return L("settings.gameMode.games");
        case Kind::FullscreenExclusions: return L("settings.gameMode.fullscreenExclusions");
        }
        return {};
    }

    void FillRunning(std::vector<DockFullscreenApplication> apps)
    {
        const bool wasUpdating = std::exchange(updating, true);
        runningApplications = std::move(apps);
        running.Items().Clear();
        running.Items().Append(winrt::box_value(L("settings.dock.fullscreenFromRunning")));
        for (const auto& app : runningApplications)
            running.Items().Append(winrt::box_value(app.name.empty()
                ? std::filesystem::path(app.executable).stem().wstring() : app.name));
        running.SelectedIndex(0);
        updating = wasUpdating;
    }

    void Choices(const muxc::ComboBox& combo, DockFullscreenPolicy selected)
    {
        combo.Items().Clear();
        for (const auto* key : {"settings.dock.fullscreenAllow",
                "settings.dock.fullscreenBlockGestures", "settings.dock.fullscreenBlockAll"})
            combo.Items().Append(winrt::box_value(L(key)));
        combo.SelectedIndex(static_cast<int>(selected));
    }

    void ClearRows()
    {
        for (auto& row : rows)
        {
            if (row.policy) row.policy.SelectionChanged(row.policyToken);
            row.remove.Click(row.removeToken);
        }
        rows.clear();
        list.Children().Clear();
    }

    void Rebuild()
    {
        ClearRows();
        for (const auto& entry : rules)
        {
            RuleRow item;
            item.remove.Content(winrt::box_value(L("app.settings.delete")));
            if (kind == Kind::DockFullscreen)
            {
                item.policy = muxc::ComboBox{};
                Choices(item.policy, entry.policy);
                item.row.Initialize(Pair(item.policy, item.remove), 380);
                const auto combo = item.policy;
                item.policyToken = combo.SelectionChanged([this, combo, path = entry.executable](const auto&, const auto&) {
                    if (CanEdit() && combo.SelectedIndex() >= 0 && edit)
                        edit(path, dock_fullscreen::Normalize(combo.SelectedIndex()));
                });
            }
            else item.row.Initialize(item.remove);
            presenter_controls::StyleSettingsSubrow(item.row.root, false, 0);
            const auto name = std::filesystem::path(entry.executable).filename().wstring();
            item.row.SetText(name, entry.executable);
            item.row.help.TextWrapping(mux::TextWrapping::NoWrap);
            item.row.help.TextTrimming(mux::TextTrimming::CharacterEllipsis);
            muxc::ToolTipService::SetToolTip(item.row.text, winrt::box_value(entry.executable));
            muxa::AutomationProperties::SetName(item.remove, L("app.settings.delete") + L" " + name);
            if (item.policy) muxa::AutomationProperties::SetName(item.policy, name + L" — " + L("settings.dock.fullscreenPolicy"));
            item.removeToken = item.remove.Click([this, path = entry.executable](const auto&, const auto&) {
                if (CanEdit() && edit) edit(path, std::nullopt);
            });
            list.Children().Append(item.row.root);
            rows.push_back(std::move(item));
        }
        title.Text(Heading() + L" (" + std::to_wstring(rules.size()) + L")");
        muxa::AutomationProperties::SetName(expander, title.Text());
    }

    bool Add(std::wstring path)
    {
        path = dock_fullscreen::NormalizeExecutable(std::move(path));
        if (path.empty())
        {
            if (kind != Kind::DockFullscreen) pathError.IsOpen(true);
            return false;
        }
        pathError.IsOpen(false);
        const auto duplicate = std::any_of(rules.begin(), rules.end(), [&](const auto& entry) {
            return dock_fullscreen::SameExecutable(entry.executable, path);
        });
        if (duplicate) return true;
        if (rules.size() >= GameModeSettings::MaxApplications)
        {
            if (kind != Kind::DockFullscreen) pathError.IsOpen(true);
            return false;
        }
        if (edit) edit(path, DockFullscreenPolicy::Allow);
        return true;
    }

    void Browse()
    {
        const auto gate = lifetime;
        const auto revision = gate->revision;
        winrt::com_ptr<IFileOpenDialog> picker;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(picker.put())))) return;
        DWORD options = 0;
        if (FAILED(picker->GetOptions(&options)) ||
            FAILED(picker->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST))) return;
        picker->SetTitle(L("settings.dock.fullscreenExceptionAdd").c_str());
        const COMDLG_FILTERSPEC filter{L"*.exe", L"*.exe"};
        if (FAILED(picker->SetFileTypes(1, &filter)) || FAILED(picker->Show(GetActiveWindow()))) return;
        if (!gate->alive || gate->revision != revision || !CanEdit()) return;
        winrt::com_ptr<IShellItem> selected;
        PWSTR raw = nullptr;
        if (FAILED(picker->GetResult(selected.put())) || FAILED(selected->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
            return;
        const std::wstring path(raw);
        CoTaskMemFree(raw);
        Add(path);
    }

    void RefreshText()
    {
        updating = true;
        Choices(defaultCombo, defaultPolicy);
        defaultRow.SetText(L("settings.dock.fullscreenDefaultPolicy"),
            L("settings.dock.fullscreenPolicy.description"));
        if (kind == Kind::DockFullscreen)
            pickerRow.SetText(L("settings.dock.fullscreenExceptions"), L("settings.dock.fullscreenExceptions.description"));
        else
        {
            pickerRow.SetText(L("settings.dock.fullscreenFromRunning"), kind == Kind::StatusBarMaximized
                ? L("statusBar.summonOnlyWhenMaximizedApps.description")
                : kind == Kind::DockMaximized ? L("settings.dock.maximizedAppExceptions.description") : L"");
            pathRow.SetText(L("settings.dock.trayMatchPath"));
            addPath.Content(winrt::box_value(L("settings.dock.trayAdd")));
            pathError.Message(L("settings.gameMode.invalidPath"));
            muxa::AutomationProperties::SetName(pathInput, pathRow.label.Text());
        }
        browse.Content(winrt::box_value(L("settings.dock.fullscreenExceptionAdd")));
        FillRunning({});
        muxa::AutomationProperties::SetName(running, L("settings.dock.fullscreenFromRunning"));
        muxa::AutomationProperties::SetName(defaultCombo, defaultRow.label.Text());
        Rebuild();
        updating = false;
    }
};

ApplicationRulesEditor::ApplicationRulesEditor(Kind kind, Localize localize, Query query,
    Edit edit, DefaultEdit editDefault)
    : impl_(std::make_unique<Impl>(kind, std::move(localize), std::move(query),
        std::move(edit), std::move(editDefault))) {}
ApplicationRulesEditor::~ApplicationRulesEditor() = default;

muxc::Expander ApplicationRulesEditor::AppendTo(const muxc::StackPanel& parent)
{
    const bool withDefault = impl_->kind == Kind::DockFullscreen;
    if (withDefault) parent.Children().Append(impl_->defaultRow.root);
    parent.Children().Append(presenter_controls::SettingsDisclosureRow(impl_->expander, parent.Children().Size() == 0));
    return impl_->expander;
}

void ApplicationRulesEditor::Apply(DockFullscreenPolicy policy, const std::vector<DockFullscreenException>& rules)
{
    impl_->updating = true;
    impl_->defaultPolicy = policy;
    impl_->defaultCombo.SelectedIndex(static_cast<int>(policy));
    if (impl_->rules != rules)
    {
        impl_->rules = rules;
        impl_->Rebuild();
    }
    impl_->updating = false;
}

void ApplicationRulesEditor::Apply(const std::vector<std::wstring>& paths)
{
    std::vector<DockFullscreenException> rules;
    for (const auto& path : paths) rules.push_back({path, DockFullscreenPolicy::Allow});
    Apply(DockFullscreenPolicy::FullProtection, rules);
}

void ApplicationRulesEditor::SetAvailability(bool active, bool editable)
{
    if (impl_->active != active || impl_->editable != editable) ++impl_->lifetime->revision;
    impl_->active = active;
    impl_->editable = editable;
    impl_->defaultRow.SetEnabled(editable);
    impl_->expander.IsEnabled(editable);
}

void ApplicationRulesEditor::RefreshText() { impl_->RefreshText(); }
mux::FrameworkElement ApplicationRulesEditor::FocusTarget(bool defaultPolicy)
{
    if (defaultPolicy) return impl_->defaultCombo;
    // Registration also looks up targets. SettingsShell expands their parents
    // only when navigating to an actual search result.
    return impl_->browse;
}

void ApplicationRulesEditor::SetPath(std::vector<std::wstring>& apps, const std::wstring& path, bool adding)
{
    const auto matches = [&](const auto& item) { return dock_fullscreen::SameExecutable(item, path); };
    if (!adding) std::erase_if(apps, matches);
    else if (apps.size() < StatusBarSettings::MaxApplications && std::none_of(apps.begin(), apps.end(), matches))
        apps.push_back(path);
}

void ApplicationRulesEditor::SetDockRule(std::vector<DockFullscreenException>& rules,
    const std::wstring& path, std::optional<DockFullscreenPolicy> policy)
{
    const auto found = std::find_if(rules.begin(), rules.end(), [&](const auto& rule) {
        return dock_fullscreen::SameExecutable(rule.executable, path);
    });
    if (found != rules.end())
    {
        if (policy) found->policy = *policy;
        else rules.erase(found);
    }
    else if (policy && rules.size() < GameModeSettings::MaxApplications)
        rules.push_back({path, *policy});
}
}
