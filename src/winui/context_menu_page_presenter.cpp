#include "pch.h"
#include <algorithm>
#include "settings/animation_preferences.h"
#include "settings/settings_snapshot.h"
#include "context_menu_page_presenter.h"
#include "settings_presenter_controls.h"
#include "ui/menu/modern_menu_appearance_rules.h"
#include "shell/shell_extension_service.h"
#include "shell/shell_extension_management.h"
#include <array>
#include <cwctype>
#include <set>
#include <shobjidl.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <wrl/client.h>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = mux::Controls;
namespace ext = snowdesktop::shell_extensions;
struct ContextMenuPagePresenter::Impl : std::enable_shared_from_this<Impl>
{
    struct Row
    {
        ext::ManagementRow model;
        muxc::Expander expander;
        muxc::Border surface;
        muxc::Border icon;
        muxc::TextBlock title, scope, mixed;
        muxc::ToggleSwitch toggle;
        muxc::StackPanel mixedActions;
        muxc::Button showAll, hideAll;
        muxc::StackPanel positionsPanel;
        struct Position { ext::Context context; muxc::Grid layout; muxc::ComboBox choice; std::function<void()> revoke; };
        std::vector<Position> positions;
        std::vector<std::function<void()>> revoke;
        std::string group;
    };
    LocalizeCallback localize;
    PersonalizationPageActions actions;
    mux::Style cardStyle;
    muxc::StackPanel root, content, managementSection;
    muxc::ItemsRepeater groups;
    winrt::Windows::Foundation::Collections::IObservableVector<winrt::Windows::Foundation::IInspectable> cardItems =
        winrt::single_threaded_observable_vector<winrt::Windows::Foundation::IInspectable>();
    muxc::ContentControl managementControls;
    muxc::Border managementCard;
    muxc::Border menuOptionsCard;
    presenter_controls::SettingRow expandQuickActionsRow, hidePageManagementRow, hideMoreManagementRow, expandAllExtensionsRow;
    muxc::ToggleSwitch expandQuickActions, hidePageManagement, hideMoreManagement, expandAllExtensions;
    presenter_controls::SettingRow submenuEntranceRow;
    muxc::ComboBox submenuEntrance;
    muxc::SelectorBar tabs;
    muxc::SelectorBarItem objectsTab, backgroundTab;
    muxc::Grid toolbar;
    muxc::TextBox search;
    muxc::Button more;
    muxc::MenuFlyoutItem refresh, chooseObject, chooseFolder, chooseDesktop;
    muxc::SelectorBar views;
    muxc::SelectorBarItem byObject, byApplication;
    ext::ManagementView mode = ext::ManagementView::Applications;
    std::string routeFocus;
    std::vector<ext::ManagementRow> filteredRows;
    muxc::TextBlock heading, status, refreshStatus;
    muxc::StackPanel refreshIndicator;
    muxc::ProgressRing refreshRing;
    mux::DispatcherTimer timer, rowTimer;
    std::vector<ext::ManagementRow> pendingRows;
    struct Card
    {
        muxc::StackPanel panel;
        muxc::Border surface;
        muxc::Expander expander{nullptr};
        winrt::weak_ref<muxc::ContentControl> host;
        muxc::Border icon;
        ext::Entry image;
        bool iconReady = false;
        muxc::TextBlock title, mixed;
        muxc::ToggleSwitch toggle;
        muxc::StackPanel mixedActions;
        muxc::Button showAll, hideAll;
        std::function<void()> revoke;
    };
    std::map<std::string, Card> sections;
    std::map<std::string, ext::ManagementCard> cardModels;
    std::vector<std::string> cardOrder;
    std::set<std::string> expandedSoftware;
    std::map<std::string, std::string> rowGroups;
    size_t nextRow = 0;
    std::vector<std::function<void()>> revoke;
    std::vector<Row> rows;
    ext::Preferences prefs;
    ext::Request request;
    ext::CatalogueView view;
    ext::Category category = ext::Category::Objects;
    ext::Category rowCategory = ext::Category::Objects;
    bool hasVisibleRows = false;
    bool extensionFocus = false;
    std::uint64_t generation = 0;
    bool active = false, closed = false, updating = false, initialized = false, sessionActive = false, routed = false, queryFailed = false;
    std::wstring L(std::string_view key) const { return localize ? localize(key) : std::wstring{}; }
    static void Column(muxc::Grid grid, double width, mux::GridUnitType unit)
    {
        muxc::ColumnDefinition column; column.Width({width, unit}); grid.ColumnDefinitions().Append(column);
    }
    explicit Impl(LocalizeCallback l, const mux::Style &style) : localize(std::move(l)), cardStyle(style)
    {
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        root.Margin({0, 0, 0, 12});
        content.Spacing(12);
        groups.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        groups.ItemsSource(cardItems);
        groups.Layout(muxc::StackLayout());
        groups.ItemTemplate(mux::Markup::XamlReader::Load(LR"(<DataTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"><ContentControl HorizontalContentAlignment="Stretch" IsTabStop="False" Margin="0,0,0,8"/></DataTemplate>)").as<mux::DataTemplate>());
        const auto realize = groups.ElementPrepared([this](auto&&, const muxc::ItemsRepeaterElementPreparedEventArgs& args) {
            const auto slot = args.Element().try_as<muxc::ContentControl>();
            if (!slot) return;
            if (closed || args.Index() < 0 || static_cast<uint32_t>(args.Index()) >= cardItems.Size()) { slot.Content(nullptr); return; }
            const auto id = winrt::to_string(winrt::unbox_value<winrt::hstring>(cardItems.GetAt(args.Index())));
            if (!cardModels.contains(id)) { slot.Content(nullptr); return; }
            Section(id);
            auto& card = sections.at(id);
            if (const auto old = card.host.get(); old && old != slot && old.Content() == card.surface) old.Content(nullptr);
            slot.Content(card.surface); card.host = winrt::make_weak(slot);
            mux::Automation::AutomationProperties::SetName(slot, CardTitle(cardModels.at(id)));
        });
        const auto recycle = groups.ElementClearing([](auto&&, const muxc::ItemsRepeaterElementClearingEventArgs& args) {
            if (const auto slot = args.Element().try_as<muxc::ContentControl>()) slot.Content(nullptr);
        });
        revoke.push_back([control = groups, realize, recycle] { control.ElementPrepared(realize); control.ElementClearing(recycle); });
        muxc::StackPanel menuOptions; menuOptions.Spacing(2);
        if (cardStyle) menuOptionsCard.Style(cardStyle);
        menuOptionsCard.Padding({0, 0, 0, 0});
        submenuEntranceRow.Initialize(submenuEntrance, 0);
        submenuEntranceRow.SetCompactEditor();
        submenuEntranceRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        expandQuickActionsRow.Initialize(expandQuickActions, 0);
        hidePageManagementRow.Initialize(hidePageManagement, 0);
        hideMoreManagementRow.Initialize(hideMoreManagement, 0);
        expandAllExtensionsRow.Initialize(expandAllExtensions, 0);
        expandQuickActionsRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        hidePageManagementRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        hideMoreManagementRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        expandAllExtensionsRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        for (const auto& toggle : {expandQuickActions, hidePageManagement, hideMoreManagement, expandAllExtensions})
        {
            toggle.OnContent(winrt::box_value(L""));
            toggle.OffContent(winrt::box_value(L""));
        }
        menuOptions.Children().Append(submenuEntranceRow.root);
        menuOptions.Children().Append(expandQuickActionsRow.root);
        menuOptions.Children().Append(hidePageManagementRow.root);
        menuOptions.Children().Append(hideMoreManagementRow.root);
        menuOptions.Children().Append(expandAllExtensionsRow.root);
        presenter_controls::UpdateSettingsSubrows(menuOptions, 0);
        menuOptionsCard.Child(menuOptions); root.Children().Append(menuOptionsCard);
        const auto entranceChanged = submenuEntrance.SelectionChanged([this](auto&&, auto&&) {
            if (closed || updating || !active || !initialized || !actions.updateGeneral) return;
            const int effect = submenuEntrance.SelectedIndex();
            if (effect < 0) return;
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [effect](auto& settings) {
                settings.contextMenuSubmenuEffect = effect;
            });
        });
        revoke.push_back([c = submenuEntrance, entranceChanged] { c.SelectionChanged(entranceChanged); });
        const auto expandChanged = expandQuickActions.Toggled([this](auto &&, auto &&) {
            if (closed || updating || !active || !initialized || !actions.updateGeneral) return;
            const bool enabled = expandQuickActions.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [enabled](auto& settings) {
                settings.contextMenuExpandQuickActions = enabled;
            });
        });
        revoke.push_back([c = expandQuickActions, expandChanged] { c.Toggled(expandChanged); });
        const auto hideChanged = hidePageManagement.Toggled([this](auto &&, auto &&) {
            if (closed || updating || !active || !initialized || !actions.updateGeneral) return;
            const bool enabled = hidePageManagement.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [enabled](auto& settings) {
                settings.contextMenuHidePageManagement = !enabled;
            });
        });
        revoke.push_back([c = hidePageManagement, hideChanged] { c.Toggled(hideChanged); });
        const auto hideMoreChanged = hideMoreManagement.Toggled([this](auto &&, auto &&) {
            if (closed || updating || !active || !initialized || !actions.updateGeneral) return;
            const bool enabled = hideMoreManagement.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [enabled](auto& settings) {
                settings.contextMenuHideMoreManagement = !enabled;
            });
        });
        revoke.push_back([c = hideMoreManagement, hideMoreChanged] { c.Toggled(hideMoreChanged); });
        const auto allChanged = expandAllExtensions.Toggled([this](auto&&, auto&&) {
            if (closed || updating || !active || !initialized || !actions.updateGeneral) return;
            const bool enabled = expandAllExtensions.IsOn();
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [enabled](auto& settings) {
                settings.shellExtensions.showAll = enabled;
            });
        });
        revoke.push_back([c = expandAllExtensions, allChanged] { c.Toggled(allChanged); });
        presenter_controls::StyleSettingsSectionHeading(heading);
        heading.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::StackPanel titleRow; titleRow.Orientation(muxc::Orientation::Horizontal); titleRow.Spacing(12);
        titleRow.Children().Append(heading);
        refreshIndicator.Orientation(muxc::Orientation::Horizontal); refreshIndicator.Spacing(6);
        refreshIndicator.VerticalAlignment(mux::VerticalAlignment::Center);
        refreshRing.Width(16); refreshRing.Height(16); refreshRing.MinWidth(0); refreshRing.MinHeight(0);
        refreshRing.IsIndeterminate(true);
        refreshStatus.FontSize(12); refreshStatus.Opacity(0.7); refreshStatus.VerticalAlignment(mux::VerticalAlignment::Center);
        refreshIndicator.Children().Append(refreshRing); refreshIndicator.Children().Append(refreshStatus);
        titleRow.Children().Append(refreshIndicator);
        managementSection.Spacing(presenter_controls::kSettingsHeadingGap);
        managementSection.Children().Append(titleRow);
        SetRefreshing(false);
        tabs.Items().Append(objectsTab); tabs.Items().Append(backgroundTab); tabs.SelectedItem(objectsTab);
        presenter_controls::HideSettingsTabScrollBar(tabs);
        presenter_controls::HideSettingsTabScrollBar(views);
        views.Items().Append(byApplication); views.Items().Append(byObject);
        views.SelectedItem(byApplication);
        muxc::Grid selectors; selectors.ColumnSpacing(16);
        Column(selectors, 1, mux::GridUnitType::Auto); Column(selectors, 1, mux::GridUnitType::Star);
        tabs.HorizontalAlignment(mux::HorizontalAlignment::Left);
        views.HorizontalAlignment(mux::HorizontalAlignment::Right);
        muxc::Grid::SetColumn(views, 1);
        selectors.Children().Append(tabs); selectors.Children().Append(views); content.Children().Append(selectors);
        Column(toolbar, 1, mux::GridUnitType::Star); Column(toolbar, 1, mux::GridUnitType::Auto);
        search.Margin({0, 0, 8, 0}); toolbar.Children().Append(search);
        muxc::Grid::SetColumn(more, 1); toolbar.Children().Append(more); content.Children().Append(toolbar);
        muxc::MenuFlyout advanced;
        advanced.Items().Append(chooseObject); advanced.Items().Append(chooseFolder); advanced.Items().Append(chooseDesktop);
        advanced.Items().Append(muxc::MenuFlyoutSeparator()); advanced.Items().Append(refresh); more.Flyout(advanced);
        status.TextWrapping(mux::TextWrapping::Wrap); status.Visibility(mux::Visibility::Collapsed); content.Children().Append(status);
        if (cardStyle) managementCard.Style(cardStyle);
        managementCard.Child(content);
        managementSection.Children().Append(managementCard);
        // The existing page ScrollViewer owns scrolling and supplies the
        // repeater's viewport; the list adds no nested scroll region.
        managementSection.Children().Append(groups);
        managementControls.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        managementControls.Content(managementSection);
        root.Children().Append(managementControls);
        timer.Interval(std::chrono::milliseconds(300));
        rowTimer.Interval(std::chrono::milliseconds(16));
        auto append = rowTimer.Tick([this](auto &&, auto &&) { AppendRows(); });
        revoke.push_back([t = rowTimer, append] { t.Tick(append); });
        auto tick = timer.Tick([this](auto &&, auto &&) { Poll(); }); revoke.push_back([t = timer, tick] { t.Tick(tick); });
        auto changed = tabs.SelectionChanged([this](auto &&, auto &&) {
            if (closed || updating) return;
            category = tabs.SelectedItem() == backgroundTab ? ext::Category::Background : ext::Category::Objects;
            Text(); BuildRows();
        }); revoke.push_back([t = tabs, changed] { t.SelectionChanged(changed); });
        auto filter = search.TextChanged([this](auto &&, auto &&) { if (!closed && !updating) BuildRows(); });
        revoke.push_back([c = search, filter] { c.TextChanged(filter); });
        const auto changedView = views.SelectionChanged([this](auto &&, auto &&) {
            if (closed || updating) return;
            mode = views.SelectedItem() == byApplication ? ext::ManagementView::Applications : ext::ManagementView::Objects;
            ClearRows(); Reload();
        }); revoke.push_back([c = views, changedView] { c.SelectionChanged(changedView); });
        auto reload = refresh.Click([this](auto &&, auto &&) { if (active && !closed) Reload(true); });
        revoke.push_back([c = refresh, reload] { c.Click(reload); });
        auto pick = chooseObject.Click([this](auto &&, auto &&) { if (active && !closed) Pick(false); });
        revoke.push_back([c = chooseObject, pick] { c.Click(pick); });
        auto folders = chooseFolder.Click([this](auto &&, auto &&) { if (active && !closed) Pick(true); });
        revoke.push_back([c = chooseFolder, folders] { c.Click(folders); });
        auto desktop = chooseDesktop.Click([this](auto &&, auto &&) {
            request = {}; request.context = ext::Context::Desktop; request.background = true; routed = false;
            mode = ext::ManagementView::Objects;
            const bool before = std::exchange(updating, true); views.SelectedItem(byObject); updating = before;
            Reload(true);
        }); revoke.push_back([c = chooseDesktop, desktop] { c.Click(desktop); });
        Text();
    }
    void Text()
    {
        const bool wasUpdating = std::exchange(updating, true);
        const int previousEffect = submenuEntrance.SelectedIndex();
        submenuEntrance.Items().Clear();
        submenuEntrance.Items().Append(winrt::box_value(L("settings.animation.option.off")));
        submenuEntrance.Items().Append(winrt::box_value(L("settings.animation.submenuEntrance.slide")));
        submenuEntrance.Items().Append(winrt::box_value(L("settings.animation.submenuEntrance.fade")));
        submenuEntrance.SelectedIndex(animation::NormalizeSubmenuEffect(previousEffect));
        updating = wasUpdating;
        submenuEntranceRow.SetText(L("settings.animation.submenuEntrance"),
            L("settings.animation.submenuEntrance.description"));
        mux::Automation::AutomationProperties::SetName(submenuEntrance,
            L("settings.animation.submenuEntrance"));
        mux::Automation::AutomationProperties::SetHelpText(submenuEntrance, submenuEntranceRow.help.Text());
        expandQuickActionsRow.SetText(L("settings.contextMenu.expandQuickActions"));
        hidePageManagementRow.SetText(L("settings.contextMenu.showPageManagement"));
        hideMoreManagementRow.SetText(L("settings.contextMenu.showMoreManagement"));
        expandAllExtensionsRow.SetText(L("settings.contextMenu.expandAllExtensions"),
            L("settings.contextMenu.expandAllExtensions.description"));
        mux::Automation::AutomationProperties::SetName(expandAllExtensions, L("settings.contextMenu.expandAllExtensions"));
        mux::Automation::AutomationProperties::SetHelpText(expandAllExtensions, expandAllExtensionsRow.help.Text());
        mux::Automation::AutomationProperties::SetName(expandQuickActions,
            L("settings.contextMenu.expandQuickActions"));
        mux::Automation::AutomationProperties::SetHelpText(expandQuickActions,
            expandQuickActionsRow.help.Text());
        mux::Automation::AutomationProperties::SetName(hidePageManagement,
            L("settings.contextMenu.showPageManagement"));
        mux::Automation::AutomationProperties::SetHelpText(hidePageManagement,
            hidePageManagementRow.help.Text());
        heading.Text(L("settings.contextMenu.extensions"));
        mux::Automation::AutomationProperties::SetName(hideMoreManagement,
            L("settings.contextMenu.showMoreManagement"));
        mux::Automation::AutomationProperties::SetHelpText(hideMoreManagement,
            hideMoreManagementRow.help.Text());
        refreshStatus.Text(L("settings.contextMenu.refreshing"));
        mux::Automation::AutomationProperties::SetName(refreshRing, L("settings.contextMenu.refreshing"));
        objectsTab.Text(L("settings.contextMenu.objects")); backgroundTab.Text(L("settings.contextMenu.background"));
        search.PlaceholderText(L("settings.contextMenu.search")); refresh.Text(L("settings.contextMenu.refresh"));
        more.Content(winrt::box_value(L("settings.contextMenu.more")));
        byObject.Text(L("settings.contextMenu.viewObjects")); byApplication.Text(L("settings.contextMenu.viewApplications"));
        mux::Automation::AutomationProperties::SetName(groups, L("settings.contextMenu.extensions"));
        chooseObject.Text(L("settings.contextMenu.inspectFiles")); chooseFolder.Text(L("settings.contextMenu.inspectFolders"));
        chooseDesktop.Text(L("settings.contextMenu.inspectDesktop"));
        chooseDesktop.Visibility(category == ext::Category::Background ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        chooseObject.Visibility(category == ext::Category::Objects ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    }
    void SetRefreshing(bool busy)
    {
        refreshRing.IsActive(busy);
        refreshIndicator.Visibility(busy ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    }
    void Cancel() { timer.Stop(); rowTimer.Stop(); SetRefreshing(false); }
    void Status(const std::wstring &text) { status.Text(text); status.Visibility(text.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible); }
    void Reload(bool refreshCatalogue = false)
    {
        if (!active || closed || !actions.contextMenu || prefs.showAll) return;
        try
        {
            request.catalogueOnly = mode == ext::ManagementView::Applications;
            view = actions.contextMenu(request, refreshCatalogue);
            queryFailed = false;
            if (!routed && !view.selection.paths.empty())
            {
                request = view.selection;
                category = !extensionFocus && (request.background || request.context == ext::Context::Desktop) ? ext::Category::Background : ext::Category::Objects;
                updating = true; tabs.SelectedItem(category == ext::Category::Objects ? objectsTab : backgroundTab); updating = false;
                routed = true; Text();
            }
            ext::MigrateAssociations(prefs, view.catalogue);
            BuildRows();
            if (view.scanning || view.menu.pending) timer.Start(); else timer.Stop();
        }
        catch (...) { queryFailed = true; SetRefreshing(false); Status(L("settings.contextMenu.failed")); timer.Stop(); }
    }
    void Poll()
    {
        if (!active || closed || !actions.contextMenu || prefs.showAll) return;
        try
        {
            request.catalogueOnly = mode == ext::ManagementView::Applications;
            auto next = actions.contextMenu(request, false);
            queryFailed = false;
            const bool changed = next.catalogue.revision != view.catalogue.revision || next.registrations.revision != view.registrations.revision;
            if (request.paths.empty() && next.selection.context == ext::Context::Desktop && !next.selection.paths.empty()) request = next.selection;
            view = std::move(next);
            if (changed) { ext::MigrateAssociations(prefs, view.catalogue); BuildRows(); }
            UpdateStatus();
            if (!view.scanning && !view.menu.pending) timer.Stop();
        }
        catch (...) { queryFailed = true; SetRefreshing(false); Status(L("settings.contextMenu.failed")); timer.Stop(); }
    }
    void Pick(bool folders)
    {
        const auto lifetime = shared_from_this();
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
        DWORD options = 0; dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_ALLOWMULTISELECT | (folders ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
        if (FAILED(dialog->Show(GetActiveWindow())) || closed || !active) return;
        Microsoft::WRL::ComPtr<IShellItemArray> selected;
        if (FAILED(dialog->GetResults(&selected))) return;
        DWORD count = 0; selected->GetCount(&count); request.paths.clear();
        for (DWORD i = 0; i < count && i < 256; ++i)
        {
            Microsoft::WRL::ComPtr<IShellItem> item; PWSTR path = nullptr;
            if (SUCCEEDED(selected->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            { request.paths.emplace_back(path); CoTaskMemFree(path); }
        }
        request.context = category == ext::Category::Background ? ext::Context::FolderBackground : ext::Context::Automatic;
        request.background = category == ext::Category::Background;
        // A background menu has exactly one directory; multi-select applies to objects.
        if (request.background && request.paths.size() > 1) request.paths.resize(1);
        if (mode == ext::ManagementView::Applications)
        {
            mode = ext::ManagementView::Objects;
            const bool before = std::exchange(updating, true); views.SelectedItem(byObject); updating = before;
        }
        Reload(true);
    }
    mux::UIElement Icon(const ext::Entry &entry)
    {
        if (entry.width > 0 && entry.height > 0 && entry.width <= 128 && entry.height <= 128 &&
            entry.pixels.size() == static_cast<size_t>(entry.width * entry.height * 4))
        {
            mux::Media::Imaging::WriteableBitmap bitmap(entry.width, entry.height);
            memcpy(bitmap.PixelBuffer().data(), entry.pixels.data(), entry.pixels.size());
            bitmap.Invalidate();
            muxc::Image image;
            image.Width(20);
            image.Height(20);
            image.Source(bitmap);
            return image;
        }
        muxc::FontIcon icon;
        icon.Glyph(L"\xE8A7");
        icon.FontSize(18);
        return icon;
    }
    void UpdateStatus()
    {
        // Report actual service work, not incremental construction of cached rows.
        const bool refreshing = active && !closed && !queryFailed && (view.scanning || view.menu.pending);
        SetRefreshing(refreshing);
        if (hasVisibleRows) Status(L"");
        else if (queryFailed) Status(L("settings.contextMenu.failed"));
        else if (HasFilters()) Status(L("settings.contextMenu.noMatches"));
        else if (refreshing) Status(L"");
        else Status(L(view.menu.error.empty() ? "settings.contextMenu.empty" : "settings.contextMenu.failed"));
    }
    bool HasFilters() const { return !search.Text().empty(); }
    std::wstring CardTitle(const ext::ManagementCard &card) const
    {
        return card.titleKey.empty() ? card.title : L(card.titleKey);
    }
    void SetCardResults(const std::string &id, bool shown)
    {
        if (closed || prefs.showAll || !active || !initialized || !cardModels.contains(id) || !actions.updateGeneral) return;
        const auto targets = cardModels.at(id).rows; const auto catalogue = view.catalogue;
        actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [targets, catalogue, scope = category, shown](auto &settings) {
            ext::MigrateAssociations(settings.shellExtensions, catalogue);
            ext::SetManagementResults(settings.shellExtensions, targets, scope, shown);
        });
    }
    void ConfigureMixedActions(muxc::StackPanel panel, muxc::Button showAll, muxc::Button hideAll)
    {
        panel.Orientation(muxc::Orientation::Horizontal); panel.Spacing(8);
        panel.HorizontalAlignment(mux::HorizontalAlignment::Right);
        panel.VerticalAlignment(mux::VerticalAlignment::Center);
        panel.Visibility(mux::Visibility::Collapsed);
        showAll.Content(winrt::box_value(L("settings.contextMenu.showAll")));
        hideAll.Content(winrt::box_value(L("settings.contextMenu.hideAll")));
        panel.Children().Append(showAll); panel.Children().Append(hideAll);
    }
    void SetRowResults(const std::string &id, bool shown)
    {
        if (closed || updating || prefs.showAll || !active || !initialized || !actions.updateGeneral) return;
        const auto *current = FindRow(id); if (!current) return;
        const auto model = current->model; const auto catalogue = view.catalogue;
        actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [model, scope = category, shown, catalogue](auto &settings) {
            ext::MigrateAssociations(settings.shellExtensions, catalogue);
            ext::SetManagementCommon(settings.shellExtensions, model, scope, shown);
        });
    }
    void UpdateCardState(const std::string& id)
    {
        const bool before = std::exchange(updating, true);
        if (sections.contains(id) && cardModels.contains(id))
        {
            auto& card = sections.at(id);
            const auto &model = cardModels.at(id); const auto state = ext::ManagementCardState(prefs, model, category);
            card.title.Text(CardTitle(model));
            if (card.expander) mux::Automation::AutomationProperties::SetName(card.expander, CardTitle(model));
            if (mode == ext::ManagementView::Applications && !model.rows.empty())
            {
                const auto& image = model.rows.front().display;
                if (!card.iconReady || card.image.width != image.width || card.image.height != image.height || card.image.pixels != image.pixels)
                { card.icon.Child(Icon(image)); card.image = image; card.iconReady = true; }
            }
            if (state) card.toggle.IsOn(*state);
            card.toggle.Visibility(state ? mux::Visibility::Visible : mux::Visibility::Collapsed);
            card.mixedActions.Visibility(state ? mux::Visibility::Collapsed : mux::Visibility::Visible);
            card.toggle.IsEnabled(active && initialized && !model.rows.empty());
            card.showAll.IsEnabled(active && initialized && !model.rows.empty());
            card.hideAll.IsEnabled(active && initialized && !model.rows.empty());
            card.mixed.Visibility(state ? mux::Visibility::Collapsed : mux::Visibility::Visible);
            mux::Automation::AutomationProperties::SetName(card.toggle, CardTitle(model) + L" " + L("settings.contextMenu.groupToggle"));
            mux::Automation::AutomationProperties::SetName(card.showAll, CardTitle(model) + L" " + L("settings.contextMenu.showAll"));
            mux::Automation::AutomationProperties::SetName(card.hideAll, CardTitle(model) + L" " + L("settings.contextMenu.hideAll"));
        }
        updating = before;
    }
    void UpdateCardStates()
    {
        for (const auto& [id, card] : sections) UpdateCardState(id);
    }
    Row *FindRow(const std::string &id)
    {
        const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto &row) { return row.model.id == id; });
        return it == rows.end() ? nullptr : &*it;
    }
    static void RemoveChild(muxc::Panel panel, mux::UIElement child)
    {
        uint32_t index = 0;
        if (panel.Children().IndexOf(child, index)) panel.Children().RemoveAt(index);
    }
    void RemoveRow(Row &row)
    {
        for (auto &r : row.revoke) r();
        for (auto &p : row.positions) p.revoke();
        if (sections.contains(row.group)) RemoveChild(sections.at(row.group).panel, row.surface);
    }
    void ClearRows()
    {
        const bool before = std::exchange(updating, true);
        rowTimer.Stop();
        for (auto &row : rows) RemoveRow(row);
        for (auto &[id, card] : sections) if (card.revoke) card.revoke();
        rows.clear(); cardItems.Clear(); sections.clear(); cardModels.clear(); cardOrder.clear(); expandedSoftware.clear(); rowGroups.clear(); pendingRows.clear(); nextRow = 0;
        updating = before;
    }
    void ReconcileCards()
    {
        const auto items = cardItems;
        for (uint32_t i = items.Size(); i > 0; --i)
        {
            const auto id = winrt::to_string(winrt::unbox_value<winrt::hstring>(items.GetAt(i - 1)));
            if (!cardModels.contains(id)) items.RemoveAt(i - 1);
        }
        for (uint32_t i = 0; i < cardOrder.size(); ++i)
        {
            const auto item = winrt::box_value(winrt::to_hstring(cardOrder[i]));
            if (i < items.Size() && winrt::unbox_value<winrt::hstring>(items.GetAt(i)) == winrt::to_hstring(cardOrder[i])) continue;
            for (uint32_t old = i + 1; old < items.Size(); ++old)
                if (winrt::unbox_value<winrt::hstring>(items.GetAt(old)) == winrt::to_hstring(cardOrder[i]))
                { items.RemoveAt(old); break; }
            items.InsertAt(i, item);
        }
    }
    void BuildRows()
    {
        rowTimer.Stop();
        // Only explicit category/localization changes reset the list. Polling,
        // refresh and search reconcile identities and preserve surviving rows.
        if (rowCategory != category) { ClearRows(); rowCategory = category; }
        const auto startPinLabel = L("settings.contextMenu.pinToStart");
        filteredRows = mode == ext::ManagementView::Applications
            ? ext::ExtensionManagementRows(view.registrations, category, std::wstring(search.Text()), startPinLabel)
            : ext::ManagementRows(view.catalogue, category, std::wstring(search.Text()));
        hasVisibleRows = !filteredRows.empty();
        std::vector<ext::ManagementCard> cards;
        if (mode == ext::ManagementView::Applications)
            for (const auto& software : filteredRows) cards.push_back({software.id, {}, software.display.label, {software}});
        else cards = ext::ManagementCards(filteredRows, category, mode);
        std::vector<ext::ManagementRow> visible;
        cardModels.clear(); cardOrder.clear(); rowGroups.clear();
        for (auto &model : cards)
        {
            cardOrder.push_back(model.id);
            if (mode == ext::ManagementView::Applications && expandedSoftware.contains(model.id))
            {
                for (auto& row : ext::ApplicationRegistrationRows(view.registrations, model.rows.front(), category, startPinLabel))
                { rowGroups[row.id] = model.id; visible.push_back(std::move(row)); }
            }
            else if (mode != ext::ManagementView::Applications)
                for (const auto &row : model.rows) { rowGroups[row.id] = model.id; visible.push_back(row); }
            cardModels.emplace(model.id, std::move(model));
        }
        pendingRows = ext::PlanManagementUpdates(rows, visible, [this](auto &row) { RemoveRow(row); });
        nextRow = 0;
        ReconcileCards();
        UpdateChoices();
        AppendRows();
        if (nextRow < pendingRows.size()) rowTimer.Start();
        UpdateStatus();
    }
    muxc::StackPanel Section(const std::string &group)
    {
        if (!sections.contains(group))
        {
            Card card; card.panel.Spacing(0);
            muxc::Grid header;
            const bool software = mode == ext::ManagementView::Applications;
            if (software)
            {
                Column(header, 1, mux::GridUnitType::Auto);
                card.icon.Width(20); card.icon.Height(20); card.icon.Margin({0, 0, 12, 0});
                card.icon.VerticalAlignment(mux::VerticalAlignment::Center);
                header.Children().Append(card.icon);
            }
            Column(header, 1, mux::GridUnitType::Star); Column(header, 1, mux::GridUnitType::Auto);
            muxc::StackPanel names; names.VerticalAlignment(mux::VerticalAlignment::Center); names.Margin({0, 0, 16, 0});
            card.title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold()); card.title.TextWrapping(mux::TextWrapping::Wrap);
            muxc::Grid::SetColumn(names, software ? 1 : 0);
            names.Children().Append(card.title); card.mixed.Text(L("settings.contextMenu.groupMixed")); card.mixed.FontSize(12);
            card.mixed.Opacity(0.7); names.Children().Append(card.mixed); header.Children().Append(names);
            card.toggle.OnContent(winrt::box_value(L"")); card.toggle.OffContent(winrt::box_value(L"")); card.toggle.MinWidth(0);
            if (software) card.toggle.Width(40);
            card.toggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
            card.toggle.VerticalAlignment(mux::VerticalAlignment::Center); muxc::Grid::SetColumn(card.toggle, software ? 2 : 1);
            header.Children().Append(card.toggle);
            ConfigureMixedActions(card.mixedActions, card.showAll, card.hideAll);
            muxc::Grid::SetColumn(card.mixedActions, software ? 2 : 1); header.Children().Append(card.mixedActions);
            header.Margin(software ? mux::Thickness{0, 0, 0, 0} : mux::Thickness{16, 12, 16, 12});
            const auto changed = card.toggle.Toggled([this, group](auto &&, auto &&) {
                if (!updating && sections.contains(group) && cardModels.contains(group) &&
                    ext::ManagementCardState(prefs, cardModels.at(group), category).has_value())
                    SetCardResults(group, sections.at(group).toggle.IsOn());
            });
            const auto show = card.showAll.Click([this, group](auto &&, auto &&) { SetCardResults(group, true); });
            const auto hide = card.hideAll.Click([this, group](auto &&, auto &&) { SetCardResults(group, false); });
            card.revoke = [toggle = card.toggle, changed, showAll = card.showAll, show, hideAll = card.hideAll, hide] {
                toggle.Toggled(changed); showAll.Click(show); hideAll.Click(hide);
            };
            if (cardStyle) card.surface.Style(cardStyle);
            card.surface.Padding({0, 0, 0, 0});
            if (software)
            {
                card.expander = muxc::Expander();
                card.expander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
                card.expander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
                presenter_controls::StyleInlineSettingsExpander(card.expander);
                card.expander.Padding({0, 0, 0, 0});
                card.expander.Resources().Insert(winrt::box_value(L"ExpanderChevronMargin"), winrt::box_value(mux::Thickness{0, 0, 8, 0}));
                card.expander.Header(header); card.expander.Content(card.panel);
                card.expander.IsExpanded(expandedSoftware.contains(group));
                const auto expanding = card.expander.Expanding([this, group](auto&&, auto&&) {
                    if (!closed && !updating && active) { expandedSoftware.insert(group); BuildRows(); }
                });
                const auto collapsed = card.expander.Collapsed([this, group](auto&&, auto&&) {
                    if (!closed && !updating && active) { expandedSoftware.erase(group); BuildRows(); }
                });
                auto previous = std::move(card.revoke);
                card.revoke = [previous = std::move(previous), control = card.expander, expanding, collapsed] {
                    previous(); control.Expanding(expanding); control.Collapsed(collapsed);
                };
                card.surface.Child(card.expander);
            }
            else { card.panel.Children().Append(header); card.surface.Child(card.panel); }
            sections.emplace(group, std::move(card));
            UpdateCardState(group);
        }
        return sections.at(group).panel;
    }
    void RemoveEmptySections()
    {
        for (auto it = sections.begin(); it != sections.end();)
            if (!cardModels.contains(it->first))
            {
                if (it->second.revoke) it->second.revoke();
                if (const auto host = it->second.host.get(); host && host.Content() == it->second.surface) host.Content(nullptr);
                it = sections.erase(it);
            }
            else ++it;
    }
    void AppendRows()
    {
        if (closed || !active) { rowTimer.Stop(); return; }
        const auto started = GetTickCount64();
        for (unsigned added = 0; nextRow < pendingRows.size() && added < 8; ++added)
        {
            const auto &entry = pendingRows[nextRow++];
            if (auto *existing = FindRow(entry.id)) UpdateRow(*existing, entry);
            else
            {
                Row row; row.model = entry;
                muxc::Grid layout; Column(layout, 32, mux::GridUnitType::Pixel); Column(layout, 1, mux::GridUnitType::Star); Column(layout, 1, mux::GridUnitType::Auto);
                layout.HorizontalAlignment(mux::HorizontalAlignment::Stretch); layout.Children().Append(row.icon);
                muxc::StackPanel names; names.VerticalAlignment(mux::VerticalAlignment::Center);
                row.title.TextWrapping(mux::TextWrapping::Wrap); names.Children().Append(row.title);
                row.scope.FontSize(12); row.scope.Opacity(0.7); row.scope.TextWrapping(mux::TextWrapping::Wrap); names.Children().Append(row.scope);
                row.scope.MaxLines(2); row.scope.TextTrimming(mux::TextTrimming::CharacterEllipsis);
                row.mixed.FontSize(12); row.mixed.Opacity(0.7); row.mixed.TextWrapping(mux::TextWrapping::Wrap); row.mixed.Text(L("settings.contextMenu.groupMixed")); names.Children().Append(row.mixed);
                names.Margin({0, 0, 16, 0}); muxc::Grid::SetColumn(names, 1); layout.Children().Append(names);
                row.toggle.OnContent(winrt::box_value(L"")); row.toggle.OffContent(winrt::box_value(L"")); row.toggle.MinWidth(0);
                row.toggle.Width(40);
                row.toggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
                row.toggle.VerticalAlignment(mux::VerticalAlignment::Center);
                muxc::Grid::SetColumn(row.toggle, 2); layout.Children().Append(row.toggle);
                ConfigureMixedActions(row.mixedActions, row.showAll, row.hideAll);
                muxc::Grid::SetColumn(row.mixedActions, 2); layout.Children().Append(row.mixedActions);
                auto token = row.toggle.Toggled([this, id = entry.id](auto &&, auto &&) {
                    if (closed || updating || prefs.showAll || !active || !initialized || !actions.updateGeneral) return;
                    const auto *current = FindRow(id); if (!current) return;
                    if (ext::ManagementCommon(prefs, current->model, category).has_value())
                        SetRowResults(id, current->toggle.IsOn());
                }); row.revoke.push_back([toggle = row.toggle, token] { toggle.Toggled(token); });
                const auto show = row.showAll.Click([this, id = entry.id](auto &&, auto &&) { SetRowResults(id, true); });
                const auto hide = row.hideAll.Click([this, id = entry.id](auto &&, auto &&) { SetRowResults(id, false); });
                row.revoke.push_back([showAll = row.showAll, show, hideAll = row.hideAll, hide] {
                    showAll.Click(show); hideAll.Click(hide);
                });
                row.expander.HorizontalAlignment(mux::HorizontalAlignment::Stretch); row.expander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
                presenter_controls::StyleInlineSettingsExpander(row.expander);
                presenter_controls::StyleSettingsSubrow(row.surface, false, 0);
                row.surface.Padding({0, 0, 0, 0});
                row.surface.MinHeight(0);
                row.surface.Child(row.expander);
                // Keep the native chevron hit area; only tighten its leading gap.
                row.expander.Resources().Insert(winrt::box_value(L"ExpanderChevronMargin"), winrt::box_value(mux::Thickness{0, 0, 8, 0}));
                row.expander.Header(layout); muxc::ToolTipService::SetToolTip(row.expander, winrt::box_value(L("settings.contextMenu.locations")));
                row.positionsPanel.Spacing(8);
                const auto expanding = row.expander.Expanding([this, id = entry.id](auto &&, auto &&) {
                    if (closed || !active) return;
                    if (auto *current = FindRow(id)) PopulatePositions(*current);
                });
                row.revoke.push_back([expander = row.expander, expanding] { expander.Expanding(expanding); });
                rows.push_back(std::move(row)); UpdateRow(rows.back(), entry);
            }
            if (GetTickCount64() - started >= 6) break;
        }
        if (nextRow >= pendingRows.size())
        {
            rowTimer.Stop(); RemoveEmptySections();
        }
    }
    void UpdateRow(Row &row, const ext::ManagementRow &entry)
    {
        const auto &group = rowGroups.at(entry.id);
        if (row.group != group)
        {
            if (sections.contains(row.group)) RemoveChild(sections.at(row.group).panel, row.surface);
            Section(group).Children().Append(row.surface); row.group = group;
        }
        // Replace only the changed row's display; the Expander and toggle retain
        // identity, focus and expansion state throughout incremental discovery.
        row.model = entry; row.title.Text(entry.display.label);
        row.icon.Child(Icon(entry.display));
        std::wstring types;
        if (mode != ext::ManagementView::Applications) for (const auto &app : entry.applications)
        {
            if (!types.empty()) types += L", ";
            types += app.id.empty() ? L("settings.contextMenu.unknownApplication") : app.name;
        }
        if (category == ext::Category::Objects && (entry.contexts & ext::ContextBit(ext::Context::File)))
        {
            std::wstring extensions;
            for (const auto &type : entry.types) if (!type.empty() && type.front() == L'.') { if (!extensions.empty()) extensions += L", "; extensions += type; }
            if (entry.types.empty() || std::find(entry.types.begin(), entry.types.end(), L"*") != entry.types.end()) extensions = L("settings.contextMenu.anyExtension");
            if (!extensions.empty()) { if (!types.empty()) types += L" · "; types += extensions; }
        }
        row.scope.Text(types); row.scope.Visibility(types.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        muxc::ToolTipService::SetToolTip(row.scope, types.empty() ? nullptr : winrt::box_value(types));
        mux::Automation::AutomationProperties::SetName(row.toggle, entry.display.label);
        mux::Automation::AutomationProperties::SetName(row.showAll, entry.display.label + L" " + L("settings.contextMenu.showAll"));
        mux::Automation::AutomationProperties::SetName(row.hideAll, entry.display.label + L" " + L("settings.contextMenu.hideAll"));
        mux::Automation::AutomationProperties::SetName(row.expander, entry.display.label + L" — " + L("settings.contextMenu.locations"));
        if (row.expander.Content()) PopulatePositions(row);
        UpdateChoices(row);
    }
    void PopulatePositions(Row &row)
    {
        std::erase_if(row.positions, [&](auto &position) {
            if (row.model.contexts & ext::ContextBit(position.context)) return false;
            position.revoke(); RemoveChild(row.positionsPanel, position.layout); return true;
        });
        for (int i = category == ext::Category::Objects ? 0 : 2; i < (category == ext::Category::Objects ? 2 : 4); ++i)
        {
            if (!(row.model.contexts & (1u << i))) continue;
            const auto context = static_cast<ext::Context>(i);
            if (std::any_of(row.positions.begin(), row.positions.end(), [&](const auto &p) { return p.context == context; })) continue;
            Row::Position position; position.context = context;
            Column(position.layout, 1, mux::GridUnitType::Star); Column(position.layout, 1, mux::GridUnitType::Auto);
            muxc::TextBlock label; const char *keys[] = {"settings.contextMenu.files", "settings.contextMenu.folders", "settings.contextMenu.folderBackground", "settings.contextMenu.desktop"};
            label.Text(L(keys[i])); label.VerticalAlignment(mux::VerticalAlignment::Center); position.layout.Children().Append(label);
            auto choice = position.choice;
            for (const auto *key : {"settings.contextMenu.inherit", "settings.contextMenu.show", "settings.contextMenu.hide"}) choice.Items().Append(winrt::box_value(L(key)));
            choice.PlaceholderText(L("settings.contextMenu.mixed"));
            mux::Automation::AutomationProperties::SetName(choice, row.model.display.label + L" " + L(keys[i]));
            muxc::Grid::SetColumn(choice, 1); position.layout.Children().Append(choice); row.positionsPanel.Children().Append(position.layout);
            const auto changed = choice.SelectionChanged([this, id = row.model.id, context, choice](auto &&, auto &&) {
                if (closed || updating || prefs.showAll || !active || !initialized || !actions.updateGeneral || choice.SelectedIndex() < 0) return;
                const auto *current = FindRow(id); if (!current) return;
                const auto model = current->model;
                const auto visibility = static_cast<ext::Visibility>(choice.SelectedIndex()); const auto catalogue = view.catalogue;
                actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, [model, context, visibility, catalogue](auto &settings) {
                    ext::MigrateAssociations(settings.shellExtensions, catalogue);
                    ext::SetManagementOverride(settings.shellExtensions, model, context, visibility);
                });
            }); position.revoke = [choice, changed] { choice.SelectionChanged(changed); };
            row.positions.push_back(std::move(position));
        }
        if (!row.expander.Content()) row.expander.Content(row.positionsPanel);
        UpdateChoices(row);
    }
    void UpdateChoices(Row &row)
    {
        const bool wasUpdating = std::exchange(updating, true);
        const auto common = ext::ManagementCommon(prefs, row.model, category);
        if (common) row.toggle.IsOn(*common);
        row.toggle.Visibility(common ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        row.mixedActions.Visibility(common ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        row.toggle.IsEnabled(active && initialized);
        row.showAll.IsEnabled(active && initialized);
        row.hideAll.IsEnabled(active && initialized);
        row.mixed.Visibility(common ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        for (auto &position : row.positions)
        {
            const auto value = ext::ManagementOverride(prefs, row.model, position.context);
            position.choice.SelectedIndex(value ? static_cast<int>(*value) : -1);
        }
        updating = wasUpdating;
    }
    void UpdateChoices() { for (auto &row : rows) UpdateChoices(row); UpdateCardStates(); }
    void Apply(const SettingsSnapshot &snapshot)
    {
        if (closed) return;
        const bool preferencesChanged = prefs != snapshot.values.general.shellExtensions || initialized != snapshot.initialized || sessionActive != snapshot.sessionActive;
        const bool allChanged = prefs.showAll != snapshot.values.general.shellExtensions.showAll;
        generation = snapshot.generation; initialized = snapshot.initialized; sessionActive = snapshot.sessionActive; prefs = snapshot.values.general.shellExtensions;
        const bool wasUpdatingOptions = std::exchange(updating, true);
        submenuEntrance.SelectedIndex(animation::NormalizeSubmenuEffect(snapshot.values.general.contextMenuSubmenuEffect));
        expandQuickActions.IsOn(snapshot.values.general.contextMenuExpandQuickActions);
        hidePageManagement.IsOn(!snapshot.values.general.contextMenuHidePageManagement);
        hideMoreManagement.IsOn(!snapshot.values.general.contextMenuHideMoreManagement);
        expandAllExtensions.IsOn(prefs.showAll);
        expandQuickActionsRow.root.Visibility(modern_menu::appearance_rules::IsWin10Style(
            static_cast<modern_menu::Appearance>(snapshot.values.personalization.contextMenuStyle))
                ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        submenuEntranceRow.SetEnabled(initialized && snapshot.sessionActive);
        expandQuickActionsRow.SetEnabled(initialized && snapshot.sessionActive);
        hidePageManagementRow.SetEnabled(initialized && snapshot.sessionActive);
        hideMoreManagementRow.SetEnabled(initialized && snapshot.sessionActive);
        expandAllExtensionsRow.SetEnabled(initialized && snapshot.sessionActive);
        const bool displayEnabled = !prefs.showAll && initialized && snapshot.sessionActive;
        managementControls.IsEnabled(displayEnabled);
        managementSection.Opacity(displayEnabled ? 1.0 : 0.55);
        presenter_controls::UpdateSettingsSubrows(menuOptionsCard.Child().as<muxc::StackPanel>(), 0);
        updating = wasUpdatingOptions;
        extensionFocus = snapshot.route.focusId == "contextMenu.extension";
        ext::MigrateAssociations(prefs, view.catalogue);
        if (preferencesChanged) UpdateChoices();
        if (routeFocus != snapshot.route.focusId)
        {
            routeFocus = snapshot.route.focusId;
            if (routeFocus == "contextMenu.application" || routeFocus == "contextMenu.extension")
            {
                mode = ext::ManagementView::Applications;
                const bool before = std::exchange(updating, true);
                views.SelectedItem(byApplication); updating = before;
                Text(); ClearRows(); if (active) BuildRows();
            }
        }
        if (!snapshot.sessionActive) Deactivate();
        else if (active && allChanged)
        {
            if (prefs.showAll)
            {
                Cancel(); view.scanning = view.menu.pending = false;
                if (actions.contextMenuClosed) actions.contextMenuClosed();
            }
            else Reload();
        }
    }
    void Deactivate()
    {
        const bool wasActive = std::exchange(active, false);
        Cancel();
        if (wasActive)
            try { if (actions.contextMenuClosed) actions.contextMenuClosed(); } catch (...) {}
    }
    void Close()
    {
        if (closed) return;
        closed = true; Deactivate();
        ClearRows();
        for (auto &r : revoke) r(); revoke.clear(); actions = {};
    }
};
ContextMenuPagePresenter::ContextMenuPagePresenter(LocalizeCallback callback, const mux::Style &cardStyle)
    : impl_(std::make_shared<Impl>(std::move(callback), cardStyle))
{
}
ContextMenuPagePresenter::~ContextMenuPagePresenter()
{
    Close();
}
void ContextMenuPagePresenter::SetActions(PersonalizationPageActions actions)
{
    impl_->actions = std::move(actions);
}
mux::UIElement ContextMenuPagePresenter::Content() const
{
    return impl_->root;
}
void ContextMenuPagePresenter::ApplySnapshot(const SettingsSnapshot &snapshot)
{
    impl_->Apply(snapshot);
}
void ContextMenuPagePresenter::RefreshLocalizedText()
{
    impl_->Text();
    impl_->ClearRows();
    if (impl_->active) impl_->BuildRows();
}
void ContextMenuPagePresenter::Activate()
{
    if (impl_->closed)
        return;
    impl_->active = true;
    impl_->mode = ext::ManagementView::Applications;
    const bool before = std::exchange(impl_->updating, true);
    impl_->views.SelectedItem(impl_->byApplication);
    impl_->updating = before;
    impl_->ClearRows();
    impl_->request = {};
    impl_->routed = false;
    impl_->Reload();
}
void ContextMenuPagePresenter::Deactivate()
{
    impl_->Deactivate();
}
void ContextMenuPagePresenter::Close()
{
    if (impl_)
        impl_->Close();
}
void ContextMenuPagePresenter::RegisterFocusTargets(const FocusRegistrar &registerFocus) const
{
    registerFocus("contextMenu.submenuEntrance", impl_->submenuEntrance);
    registerFocus("contextMenu.expandQuickActions", impl_->expandQuickActions);
    registerFocus("contextMenu.expandAllExtensions", impl_->expandAllExtensions);
    registerFocus("contextMenu.hidePageManagement", impl_->hidePageManagement);
    registerFocus("contextMenu.hideMoreManagement", impl_->hideMoreManagement);
    registerFocus("contextMenu.extensions", impl_->tabs);
    registerFocus("contextMenu.items", impl_->search);
    registerFocus("contextMenu.application", impl_->views);
    registerFocus("contextMenu.extension", impl_->views);
    registerFocus("contextMenu.batch", impl_->views);
}
} // namespace snowdesktop::winui
