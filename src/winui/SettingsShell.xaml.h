#pragma once

#include "windows_compat.h"
#include "SettingsShell.g.h"

#include "settings/home_about_status.h"
#include "settings/settings_fwd.h"
#include "dock/dock_layout_settings.h"
#include "settings/settings_search_index.h"
#include "backup_data_page_presenter.h"
#include "animation_performance_page_presenter.h"
#include "desktop_page_presenter.h"
#include "desktop_style_page_presenter.h"
#include "dock_page_presenter.h"
#include "game_mode_page_presenter.h"
#include "status_bar_page_presenter.h"
#include "general_page_presenter.h"
#include "calendar_page_presenter.h"
#include "screen_time_page_presenter.h"
#include "context_menu_page_presenter.h"
#include "home_about_page_presenter.h"
#include "runtime_modules_page_presenter.h"
#include "page_layout_page_presenter.h"
#include "large_icon_page_presenter.h"
#include "icon_library_page_presenter.h"
#include "icon_appearance_presenter.h"
#include "personalization_page_presenter.h"
#include "theme_library_actions.h"
#include "settings_shell_navigation.h"
#include "settings_focus_feedback.h"
#include "widget_settings_presenter.h"
#include "widget_settings_runtime_status.h"
#include "widgets_page_presenter.h"

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace winrt::SnowDesktop::implementation
{

enum class SettingsShellInfoSeverity : std::uint8_t
{
    Informational,
    Success,
    Warning,
    Error,
};

struct SettingsShellProgress
{
    std::uint64_t generation = 0;
    std::wstring title;
    std::wstring message;
    bool indeterminate = true;
    double value = 0.0;
    bool cancellable = false;
};

struct SettingsShellDialogRequest
{
    struct PreviewImage { std::wstring title, path; };
    struct DetailsList { std::wstring title; std::vector<std::wstring> items; };
    struct TextInput
    {
        std::wstring label, value;
        std::int32_t maxLength = 60;
        std::function<void(std::wstring)> completed;
    };
    std::uint64_t generation = 0;
    std::wstring title;
    std::wstring message;
    std::wstring primaryButtonText;
    std::wstring closeButtonText;
    bool destructive = false;
    bool defaultClose = false;
    std::wstring previewImagePath;
    std::vector<PreviewImage> previewImages;
    std::optional<TextInput> textInput;
    std::optional<DetailsList> detailsList;
};

/**
 * WinUI 3 settings-center view hosted by DesktopWindowXamlSource.
 *
 * This type deliberately owns presentation state only.  SettingsController,
 * search indexing, persistence and widget operations remain native services
 * injected through snapshots and callbacks.
 */
struct SettingsShell : SettingsShellT<SettingsShell>
{
    using LocalizeCallback =
        std::function<std::wstring(std::string_view key)>;
    using RouteRequestedCallback =
        std::function<void(const snowdesktop::SettingsRoute& route)>;
    using SearchRequestedCallback = std::function<void(
        std::wstring query,
        std::uint64_t generation,
        std::uint64_t requestId)>;
    using CancelOperationCallback =
        std::function<void(std::uint64_t generation)>;
    using ActualThemeChangedCallback = std::function<void(bool darkTheme)>;
    using DialogCompletedCallback = std::function<void(bool confirmed)>;

    SettingsShell();
    ~SettingsShell();

    SettingsShell(const SettingsShell&) = delete;
    SettingsShell& operator=(const SettingsShell&) = delete;

    void Close() noexcept;
    /** Release route-specific controls while retaining the process WinUI root. */
    void ReleaseSessionResources() noexcept;

    void SetLocalizer(LocalizeCallback localizer);
    void RefreshLocalizedText();
    /** Refresh Windows-owned state exposed by cached page presenters. */
    void RefreshRuntimeState() noexcept;

    /** Keep the root transparent only while the Island backdrop is active. */
    void SetSystemBackdropActive(bool active) noexcept;
    void SetActualThemeChangedCallback(ActualThemeChangedCallback callback);

    /** Supplies AppWindow-reserved caption insets in XAML DIPs. */
    void SetIntegratedTitleBarInsets(double leftInset, double rightInset);

    void SetRouteRequestedCallback(RouteRequestedCallback callback);
    void SetSearchRequestedCallback(SearchRequestedCallback callback);
    void SetCancelOperationCallback(CancelOperationCallback callback);
    void SetCalendarPageActions(snowdesktop::winui::CalendarPageActions actions);
    void SetScreenTimePageActions(snowdesktop::winui::ScreenTimePageActions actions);
    void SetGeneralPageActions(
        snowdesktop::winui::GeneralPageActions actions);
    void SetPersonalizationPageActions(
        snowdesktop::winui::PersonalizationPageActions actions);
    void SetDesktopPageActions(
        snowdesktop::winui::DesktopPageActions actions);
    void SetDockPageActions(
        snowdesktop::winui::DockPageActions actions);
    void SetRuntimeModulesQuery(snowdesktop::winui::RuntimeModulesQuery query) { runtimeModulesQuery_ = std::move(query); }
    void SetHomeAboutPageActions(
        snowdesktop::winui::HomeAboutPageActions actions);
    void SetPageLayoutPageActions(
        snowdesktop::winui::PageLayoutPageActions actions);
    void SetLargeIconSettingsAction(snowdesktop::LargeIconSettingsAction action);
    void SetIconLibraryAction(snowdesktop::IconLibraryAction action);
    void SetIconAppearanceAction(snowdesktop::IconAppearanceAction action);
    void OpenRequestedIconAppearance();
    void RefreshIconAppearanceList()
    {
        if (sessionActive_ && iconAppearancePage_ && navigation_.Route().page == snowdesktop::SettingsPage::AppearanceIconBeautification)
            iconAppearancePage_->Activate();
    }
    [[nodiscard]] bool ApplyHomeAboutStatusPatch(
        const snowdesktop::settings::HomeAboutStatusPatch& patch);
    using WidgetLocation = std::pair<std::wstring, std::wstring>;
    void SetWidgetLocationProvider(std::function<std::pair<std::wstring, std::wstring>(std::wstring)> provider)
    { widgetLocation_ = std::move(provider); }
    void SetModPages(const std::vector<snowdesktop::widget_runtime::WidgetInstanceSettingsPage>& pages);
    void SetWidgetSettingsService(
        snowdesktop::widget_runtime::IWidgetSettingsService* service) noexcept;
    /** Bind a current component snapshot; replaying the bound revision is safe. */
    [[nodiscard]] bool ApplyWidgetSettingsSnapshot(
        const snowdesktop::widget_runtime::WidgetSettingsSnapshot& snapshot);
    void ShowUnavailableWidgetSettings(std::wstring instanceId,
        std::optional<snowdesktop::winui::WidgetSettingsRuntimeStatus> status,
        std::function<void(snowdesktop::widget_runtime::WidgetHostAction)> recover);
    [[nodiscard]] bool HasUnavailableWidgetSettings() const noexcept;
    void SetWidgetsPageActions(
        snowdesktop::winui::WidgetsPageActions actions);
    [[nodiscard]] bool ApplyWidgetsPageSnapshot(
        const snowdesktop::winui::WidgetsPageSnapshot& snapshot);
    void SetBackupDataPageActions(
        snowdesktop::winui::BackupDataPageActions actions);
    [[nodiscard]] bool ApplyBackupDataPageSnapshot(
        const snowdesktop::winui::BackupDataPageSnapshot& snapshot);

    [[nodiscard]] bool IsHotkeyCaptureActive() const noexcept;
    void CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey);

    /** Flush the active declarative component editor before route/close. */
    [[nodiscard]] snowdesktop::widget_runtime::WidgetSettingMutationResult
        FlushPendingWidgetSettings();

    /** Pause active page input while the reusable top-level HWND is hidden. */
    void SuspendInteraction() noexcept;
    /** Rebind and reactivate the current route after the HWND is shown again. */
    void ResumeInteraction() noexcept;

    /**
     * Applies an immutable controller publication.  Returns false for an
     * invalid route or a stale generation/revision pair.
     */
    [[nodiscard]] bool ApplySnapshot(
        const snowdesktop::SettingsSnapshot& snapshot) noexcept;
    [[nodiscard]] bool TryApplyContentMigration(
        const snowdesktop::SettingsSnapshot& previous,
        const snowdesktop::SettingsSnapshot& next);

    /**
     * Navigates presentation state.  notifyHost is reserved for user-like
     * entry points (search, breadcrumb, compatibility wrappers).
     */
    [[nodiscard]] bool Navigate(
        const snowdesktop::SettingsRoute& route,
        bool notifyHost = false) noexcept;

    [[nodiscard]] snowdesktop::SettingsRoute CurrentRoute() const;
    // Explicit requests may repeat a route after its modal picker has closed.
    void OpenRequestedIconPicker()
    {
        if (sessionActive_ && iconLibraryPage_ && navigation_.Route().page == snowdesktop::SettingsPage::IconLibrary)
            iconLibraryPage_->Activate(navigation_.Route().itemKey);
    }
    [[nodiscard]] std::uint64_t CurrentGeneration() const noexcept;
    [[nodiscard]] std::uint64_t CurrentRevision() const noexcept;

    void SetDebugPageVisible(bool visible);
    /** Shows an accessible attention dot when a selected Agent Skill is stale. */
    void SetAgentSkillUpdateAvailable(bool available);
    void SetControlSkillUpdateAvailable(bool available);

    /**
     * Replaces AutoSuggestBox results for the current query.  A result from a
     * closed/reloaded generation or superseded request is ignored.
     */
    [[nodiscard]] bool SetSearchResults(
        std::vector<snowdesktop::SettingsSearchResult> results,
        std::uint64_t generation,
        std::uint64_t requestId) noexcept;
    void ClearSearch();
    [[nodiscard]] std::uint64_t CurrentSearchRequestId() const noexcept;

    void RegisterFocusTarget(
        std::string focusId,
        const winrt::Microsoft::UI::Xaml::FrameworkElement& element);
    void UnregisterFocusTarget(std::string_view focusId);

    [[nodiscard]] bool ShowInfoForGeneration(
        std::uint64_t generation,
        SettingsShellInfoSeverity severity,
        std::wstring title,
        std::wstring message,
        bool closable = true) noexcept;
    void ClearInfo() noexcept;

    [[nodiscard]] bool ShowProgress(
        const SettingsShellProgress& progress) noexcept;
    void HideProgress(std::uint64_t generation) noexcept;

    void ShowConfirmation(
        SettingsShellDialogRequest request,
        DialogCompletedCallback completed);
    void ShowWidgetInstallConfirmation(
        std::uint64_t generation,
        snowdesktop::winui::WidgetInstallConfirmationRequest request,
        DialogCompletedCallback completed);
    void ShowWidgetPermissionEditor(
        std::uint64_t generation,
        snowdesktop::winui::WidgetPermissionEditorRequest request,
        snowdesktop::winui::WidgetsPageActions::PermissionEditorCompletion
            completed);

private:
    snowdesktop::winui::RuntimeModulesQuery runtimeModulesQuery_;
    std::unique_ptr<snowdesktop::winui::RuntimeModulesPagePresenter> runtimeModulesPage_;
    bool agentOperationsEnabled_ = false;
    snowdesktop::runtime_modules::Policy runtimeModulePolicy_;
    winrt::Microsoft::UI::Xaml::Controls::InfoBar moduleNotice_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::InfoBar moduleLoadNotice_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::InfoBar shellSymbolNotice_{nullptr};
    winrt::Microsoft::UI::Xaml::DispatcherTimer moduleLoadNoticeTimer_;
    bool moduleLoadNoticePending_ = false;
    std::vector<std::pair<winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::Control>, bool>> moduleRestrictedControls_;
    void RestoreModuleControls();
    void ApplyModuleRestrictions();
    void RefreshModuleLoadNotice();
    void HookEvents();
    void UnhookEvents() noexcept;
    void NavigateBack();
    void OpenPaneAndFocusSearch();
    void UpdateCompactSearchButtonVisibility() noexcept;
    void NotifyActualThemeChanged() noexcept;
    void RenderRoute(
        bool forcePageCards = false,
        bool scheduleFocus = true);
    void RenderNavigationSelection(bool revealCurrent);
    void QueueNavigationSelection(const snowdesktop::SettingsRoute& route);
    void CancelNavigationSelection() noexcept;
    void ApplyNavigationIcons();
    void RenderPageHeaderIcon();
    void RenderPageHeading();
    void RenderBreadcrumb();
    void RenderPageCards(bool forcePageCards = false);
    [[nodiscard]] winrt::Microsoft::UI::Xaml::UIElement RenderUnavailableWidgetSettings();
    void EnsurePresentersForPage(snowdesktop::SettingsPage page);
    void ApplyDesktopStyle(std::string preset, bool animations,
        DockPosition companionPosition = DockPosition::Bottom, bool companionAttached = false);
    [[nodiscard]] bool EnsureWidgetSettingsPresenter() noexcept;
    void RenderConditionalPages();
    void RenderAgentSkillUpdateBadge();
    void RenderControllerStatus(
        const snowdesktop::SettingsSnapshot& snapshot);
    void ScheduleFocus();
    [[nodiscard]] winrt::Microsoft::UI::Xaml::FrameworkElement ResolveConditionalFocusTarget(
        bool reveal, snowdesktop::winui::SettingsFocusPrerequisite& prerequisite);
    [[nodiscard]] std::wstring FocusPrerequisiteMessage(
        const snowdesktop::winui::SettingsFocusPrerequisite& prerequisite) const;
    void RefreshFocusPrerequisite();
    void HighlightSetting(const winrt::Microsoft::UI::Xaml::FrameworkElement& target,
        const std::wstring& prerequisiteMessage);
    void StopFocusHighlight() noexcept;
    void UpdateFocusHighlight();
    void FocusPendingTarget();

    void RequestRoute(const snowdesktop::SettingsRoute& route);
    [[nodiscard]] std::wstring Localize(std::string_view key) const;
    [[nodiscard]] std::wstring PageTitleText(
        snowdesktop::SettingsPage page) const;
    [[nodiscard]] std::wstring PageSubjectName(
        snowdesktop::SettingsPage page) const;
    [[nodiscard]] std::wstring PageDescriptionText(
        snowdesktop::SettingsPage page) const;

    [[nodiscard]] winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem
        NavigationItemForPage(snowdesktop::SettingsPage page);
    void ShowSearchSuggestions();
    [[nodiscard]] bool TrySelectSearchResult(
        const winrt::Windows::Foundation::IInspectable& selectedItem);

    winrt::Microsoft::UI::Xaml::Controls::Border CreatePlaceholderCard(
        std::string focusId,
        std::string_view titleKey,
        std::string_view descriptionKey);

    winrt::fire_and_forget ShowConfirmationAsync(
        SettingsShellDialogRequest request,
        DialogCompletedCallback completed);
    winrt::fire_and_forget ShowWidgetInstallConfirmationAsync(
        std::uint64_t generation,
        snowdesktop::SettingsRoute route,
        snowdesktop::winui::WidgetInstallConfirmationRequest request,
        DialogCompletedCallback completed);
    winrt::fire_and_forget ShowWidgetPermissionEditorAsync(
        std::uint64_t generation,
        snowdesktop::SettingsRoute route,
        snowdesktop::winui::WidgetPermissionEditorRequest request,
        snowdesktop::winui::WidgetsPageActions::PermissionEditorCompletion
            completed);

    LocalizeCallback localizer_;
    RouteRequestedCallback routeRequested_;
    SearchRequestedCallback searchRequested_;
    CancelOperationCallback cancelOperation_;
    ActualThemeChangedCallback actualThemeChanged_;
    snowdesktop::winui::GeneralPageActions generalPageActions_;
    snowdesktop::winui::CalendarPageActions calendarPageActions_;
    std::unique_ptr<snowdesktop::winui::CalendarPagePresenter> calendarPage_;
    bool screenTimeEnabled_ = true;
    snowdesktop::winui::ScreenTimePageActions screenTimePageActions_;
    std::unique_ptr<snowdesktop::winui::ScreenTimePagePresenter> screenTimePage_;
    std::unique_ptr<snowdesktop::winui::ContextMenuPagePresenter> contextMenuPage_;
    struct ThemeReadPass;
    ThemeReadPass* themeReadPass_ = nullptr;
    snowdesktop::winui::ThemeLibraryAction ShareThemeRead(snowdesktop::winui::ThemeLibraryAction action);
    snowdesktop::winui::PersonalizationPageActions
        personalizationPageActions_;
    snowdesktop::winui::DesktopPageActions desktopPageActions_;
    snowdesktop::winui::DockPageActions dockPageActions_;
    snowdesktop::winui::HomeAboutPageActions homeAboutPageActions_;
    snowdesktop::winui::PageLayoutPageActions pageLayoutPageActions_;
    snowdesktop::LargeIconSettingsAction largeIconSettingsAction_;
    std::unique_ptr<snowdesktop::winui::LargeIconPagePresenter> largeIconPage_;
    snowdesktop::IconAppearanceAction iconAppearanceAction_;
    std::unique_ptr<snowdesktop::winui::IconAppearancePresenter> iconAppearancePage_;
    snowdesktop::IconLibraryAction iconLibraryAction_;
    std::unique_ptr<snowdesktop::winui::IconLibraryPagePresenter> iconLibraryPage_;
    snowdesktop::winui::WidgetsPageActions widgetsPageActions_;
    snowdesktop::winui::BackupDataPageActions backupDataPageActions_;

    std::unique_ptr<snowdesktop::winui::GeneralPagePresenter> generalPage_;
    std::unique_ptr<snowdesktop::winui::PersonalizationPagePresenter>
        personalizationPage_;
    std::unique_ptr<snowdesktop::winui::DesktopPagePresenter> desktopPage_;
    std::unique_ptr<snowdesktop::winui::DesktopStylePagePresenter> desktopStylePage_;
    std::unique_ptr<snowdesktop::winui::DockPagePresenter> dockPage_;
    std::unique_ptr<snowdesktop::winui::GameModePagePresenter> gameModePage_;
    std::unique_ptr<snowdesktop::winui::StatusBarPagePresenter> statusBarPage_;
    std::unique_ptr<snowdesktop::winui::AnimationPerformancePagePresenter> animationPage_;
    std::unique_ptr<snowdesktop::winui::HomeAboutPagePresenter>
        homeAboutPage_;
    std::unique_ptr<snowdesktop::winui::PageLayoutPagePresenter>
        pageLayoutPage_;
    snowdesktop::widget_runtime::IWidgetSettingsService*
        widgetSettingsService_ = nullptr;
    std::unique_ptr<snowdesktop::winui::WidgetSettingsPresenter>
        widgetSettingsPage_;
    struct UnavailableWidgetSettings
    {
        std::wstring instanceId;
        std::optional<snowdesktop::winui::WidgetSettingsRuntimeStatus> status;
        std::function<void(snowdesktop::widget_runtime::WidgetHostAction)> recover;
    };
    std::optional<UnavailableWidgetSettings> unavailableWidgetSettings_;
    std::unique_ptr<snowdesktop::winui::WidgetsPagePresenter>
        widgetsPage_;
    std::unique_ptr<snowdesktop::winui::BackupDataPagePresenter>
        backupDataPage_;

    snowdesktop::winui::SettingsShellNavigationState navigation_;
    winrt::Microsoft::UI::Xaml::Media::CompositionTarget::Rendering_revoker selectionFrame_;
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer selectionFallback_{nullptr};
    std::uint64_t selectionVersion_ = 0;
    snowdesktop::winui::SettingsShellNavigationFeedback navigationFeedback_;
    std::vector<snowdesktop::SettingsSearchResult> searchResults_;
    std::vector<snowdesktop::widget_runtime::WidgetInstanceSettingsPage> modPages_;
    const snowdesktop::widget_runtime::WidgetInstanceSettingsPage* ModPageFor(std::wstring_view id) const;
    WidgetLocation currentLocation_;
    std::function<std::pair<std::wstring, std::wstring>(std::wstring)> widgetLocation_;
    std::vector<snowdesktop::SettingsRoute> breadcrumbRoutes_;
    winrt::Windows::Foundation::Collections::IObservableVector<
        winrt::Windows::Foundation::IInspectable> searchItems_{nullptr};
    std::unordered_map<std::string,
        winrt::weak_ref<winrt::Microsoft::UI::Xaml::FrameworkElement>>
        focusTargets_;

    winrt::Microsoft::UI::Xaml::Controls::ContentDialog activeDialog_{nullptr};
    winrt::Microsoft::UI::Xaml::Media::Brush
        solidFallbackBackground_{nullptr};
    double integratedTitleBarLeftInset_ = -1.0;
    double integratedTitleBarRightInset_ = -1.0;
    std::uint64_t searchRequestId_ = 0;
    std::uint64_t progressGeneration_ = 0;
    std::optional<snowdesktop::SettingsRoute> renderedPageRoute_;
    std::unordered_map<snowdesktop::SettingsPage, double> pageOffsets_;
    double largeIconParentOffset_ = 0;
    bool restoreLargeIconParent_ = false;
    winrt::weak_ref<winrt::Microsoft::UI::Xaml::FrameworkElement> largeIconParentFocus_;
    winrt::weak_ref<winrt::Microsoft::UI::Xaml::FrameworkElement> highlightTarget_;
    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard focusAnimation_{nullptr};
    winrt::event_token focusAnimationCompletedToken_{};
    std::uint64_t focusAnimationSerial_ = 0;
    bool focusPendingLayout_ = false;
    std::uint32_t ownerThreadId_ = 0;
    bool updatingNavigation_ = false;
    bool updatingSearch_ = false;
    bool focusSearchWhenPaneOpens_ = false;
    bool sessionActive_ = false;
    bool desktopStyleDockEnabled_ = false;
    bool closed_ = false;
    bool agentSkillUpdateAvailable_ = false;
    bool controlSkillUpdateAvailable_ = false;
    std::optional<bool> navigationIconsHighContrast_;

    winrt::event_token actualThemeChangedToken_{};
    winrt::event_token guideReturnToken_{}, guideReturnCloseToken_{}, focusLayoutToken_{};
    winrt::event_token backKeyboardAcceleratorToken_{};
    winrt::event_token searchKeyboardAcceleratorToken_{};
    winrt::event_token compactSearchButtonClickToken_{};
    winrt::event_token paneOpeningToken_{};
    winrt::event_token paneOpenedToken_{};
    winrt::event_token paneClosedToken_{};
    winrt::event_token navigationDisplayModeChangedToken_{};
    winrt::event_token selectionChangedToken_{};
    winrt::event_token breadcrumbClickedToken_{};
    winrt::event_token searchTextChangedToken_{};
    winrt::event_token searchQuerySubmittedToken_{};
    winrt::event_token searchItemClickToken_{};
    winrt::event_token searchKeyToken_{};
    bool searchFocused_ = false;
    winrt::event_token searchGotFocusToken_{};
    winrt::event_token searchLostFocusToken_{};
    winrt::event_token searchSizeToken_{};
    winrt::event_token cancelOperationToken_{};
    winrt::Windows::Foundation::IInspectable
        shellPointerPressedHandler_{nullptr};
};

} // namespace winrt::SnowDesktop::implementation

namespace winrt::SnowDesktop::factory_implementation
{
struct SettingsShell :
    SettingsShellT<SettingsShell, implementation::SettingsShell>
{
};
}
