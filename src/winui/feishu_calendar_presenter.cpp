#include "pch.h"
#include "feishu_calendar_presenter.h"
#include "feishu_extras_presenter.h"

#include "common/utils.h"
#include "settings_presenter_controls.h"

#include <algorithm>
#include <array>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.Foundation.h>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using calendar::FeishuAction;
using calendar::FeishuCommand;
using calendar::FeishuResult;

namespace
{
struct SetupStep
{
    const wchar_t* url;
    const char* link;
    const char* description;
};

constexpr std::array FeishuSetupSteps{
    SetupStep{L"https://open.feishu.cn/app", "settings.calendar.feishuConsoleLink", "settings.calendar.feishuSetup"},
    SetupStep{L"https://open.feishu.cn/document/server-docs/application-scope/introduction",
        "settings.calendar.feishuPermissionsLink", "settings.calendar.feishuSetupPermissions"},
    SetupStep{L"https://open.feishu.cn/document/sso/web-application-end-user-consent/webapp-incremental-authorization-access-guide",
        "settings.calendar.feishuRedirectLink", "settings.calendar.feishuSetupRedirect"},
};
}

struct FeishuCalendarPresenter::Impl
{
    Localizer localize;
    Snapshot snapshot;
    Submit submit;
    calendar::FeishuSnapshot state;
    muxc::StackPanel root, form, choices, controls;
    muxc::TextBlock heading{nullptr};
    std::array<muxc::HyperlinkButton, FeishuSetupSteps.size()> setupLinks;
    std::array<muxc::TextBlock, FeishuSetupSteps.size()> setupDescriptions;
    muxc::TextBox appId, redirect;
    muxc::PasswordBox secret, callback;
    muxc::CheckBox taskAccess;
    muxc::HyperlinkButton connect, authLink;
    muxc::Button authorize, finish, apply, refresh, disconnect;
    muxc::InfoBar feedback;
    std::vector<std::pair<std::string, muxc::CheckBox>> checks;
    bool formOpen = false;
    std::unique_ptr<FeishuExtrasPresenter> extras;

    Impl(const mux::Style& style, Localizer labels, Snapshot read, Submit write)
        : localize(std::move(labels)), snapshot(std::move(read)), submit(std::move(write))
    {
        root.Spacing(8);
        form.Spacing(8);
        choices.Spacing(2);
        controls.Spacing(8);
        muxc::Border card;
        muxc::StackPanel cardContent;
        cardContent.Spacing(8);
        presenter_controls::InitializeSettingsGroup(card, nullptr, cardContent, style, true);
        root.Children().Append(card);
        for (std::size_t index = 0; index < FeishuSetupSteps.size(); ++index)
        {
            muxc::StackPanel step;
            const auto& link = setupLinks[index];
            const auto& description = setupDescriptions[index];
            link.NavigateUri(winrt::Windows::Foundation::Uri(FeishuSetupSteps[index].url));
            link.Padding({0, 0, 0, 0});
            link.MinHeight(28);
            description.TextWrapping(mux::TextWrapping::Wrap);
            step.Children().Append(link);
            step.Children().Append(description);
            form.Children().Append(step);
        }
        appId.MaxLength(128);
        secret.MaxLength(512);
        redirect.MaxLength(1024);
        callback.MaxLength(8192);
        presenter_controls::ConfigureSettingsHeadingLink(connect);
        presenter_controls::SettingRow headingRow;
        headingRow.Initialize(connect, 0.0);
        headingRow.SetCompactEditor();
        headingRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        heading = headingRow.label;
        presenter_controls::StyleSettingsSectionHeading(heading);
        cardContent.Children().Append(headingRow.root);
        feedback.IsClosable(false);
        presenter_controls::BindInfoBarVisibility(feedback);
        for (const mux::UIElement& item : std::array<mux::UIElement, 7>{
            appId, secret, redirect, taskAccess, authorize, authLink, callback})
            form.Children().Append(item);
        form.Children().Append(finish);
        for (const mux::UIElement& item : std::array<mux::UIElement, 3>{apply, refresh, disconnect})
            controls.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{form, choices, controls, feedback})
            cardContent.Children().Append(item);
        extras = std::make_unique<FeishuExtrasPresenter>(localize, [this](calendar::FeishuExtraCommand command) {
            FeishuCommand request;
            request.action = FeishuAction::Extra;
            request.extra = std::move(command);
            return Send(std::move(request));
        });
        root.Children().Append(extras->Content());
        extras->Update(state);
        connect.Click([this](const auto&, const auto&) {
            formOpen = !formOpen;
            Render();
        });
        authorize.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::Authorize;
            command.appId = WideToUtf8(std::wstring(appId.Text()));
            command.appSecret = WideToUtf8(std::wstring(secret.Password()));
            command.redirectUri = WideToUtf8(std::wstring(redirect.Text()));
            command.authorizeTasks = taskAccess.IsChecked() && taskAccess.IsChecked().Value();
            if (Send(std::move(command))) secret.Password(L"");
        });
        finish.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::Connect;
            command.callback = WideToUtf8(std::wstring(callback.Password()));
            if (Send(std::move(command))) callback.Password(L"");
        });
        apply.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::SelectCalendars;
            for (const auto& [id, box] : checks)
                if (box.IsChecked() && box.IsChecked().Value()) command.selected.push_back(id);
            Send(std::move(command));
        });
        refresh.Click([this](const auto&, const auto&) { Send({}); });
        disconnect.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::Disconnect;
            Send(std::move(command));
        });
        Localize();
        Render();
    }

    std::wstring L(std::string_view key) const { return localize(key); }

    void Feedback(FeishuResult result, int code, bool authorizationInput = false)
    {
        if (result == FeishuResult::Ready)
        {
            feedback.IsOpen(false);
            return;
        }
        const auto key = result == FeishuResult::Busy ? "settings.calendar.subscriptionPending" :
            result == FeishuResult::InvalidCallback ? "settings.calendar.feishuCallbackError" :
            result == FeishuResult::Unauthorized ? "settings.calendar.feishuPermissionError" :
            result == FeishuResult::InvalidInput && authorizationInput ? "settings.calendar.feishuSetupError" :
            result == FeishuResult::InvalidInput ? "settings.calendar.invalid" :
            result == FeishuResult::LocalRetained ? "settings.calendar.feishuLocalRetained" :
            "settings.calendar.failed";
        feedback.Severity(result == FeishuResult::Busy ? muxc::InfoBarSeverity::Informational :
            muxc::InfoBarSeverity::Warning);
        feedback.Message(L(key) + (code > 0 ? L" (" + std::to_wstring(code) + L")" : L""));
        feedback.IsOpen(true);
    }

    bool Send(FeishuCommand command)
    {
        try
        {
            const bool authorizationInput = command.action == FeishuAction::Authorize;
            const auto result = submit(std::move(command));
            Feedback(result, 0, authorizationInput);
            if (result != FeishuResult::Ready) return false;
            Refresh();
            return true;
        }
        catch (...)
        {
            Feedback(FeishuResult::Unavailable, 0);
            return false;
        }
    }

    void Refresh()
    {
        try
        {
            auto current = snapshot(state.revision);
            if (!current) return;
            const bool rebuild = current->calendars != state.calendars || current->selected != state.selected;
            if (current->connected && (!state.connected ||
                (state.busy && !current->busy && current->result == FeishuResult::Ready)))
                formOpen = false;
            state = std::move(*current);
            if (rebuild)
            {
                choices.Children().Clear();
                checks.clear();
                for (const auto& item : state.calendars)
                {
                    muxc::CheckBox box;
                    box.Content(winrt::box_value(Utf8ToWide(item.name)));
                    box.IsChecked(std::ranges::find(state.selected, item.id) != state.selected.end());
                    choices.Children().Append(box);
                    checks.emplace_back(item.id, box);
                }
            }
            Render();
            extras->Update(state);
            Feedback(state.busy ? FeishuResult::Busy : state.result, state.busy ? 0 : state.errorCode);
        }
        catch (...)
        {
            Feedback(FeishuResult::Unavailable, 0);
        }
    }

    void Render()
    {
        const auto visible = [](bool value) { return value ? mux::Visibility::Visible : mux::Visibility::Collapsed; };
        connect.Content(winrt::box_value(L(state.connected ?
            "settings.calendar.feishuReconnect" : "settings.calendar.feishuConnect")));
        connect.IsEnabled(!state.busy);
        form.Visibility(visible(formOpen));
        form.IsHitTestVisible(!state.busy);
        const bool hasLink = !state.authorizationUrl.empty();
        authLink.NavigateUri(hasLink ? winrt::Windows::Foundation::Uri(state.authorizationUrl) :
            winrt::Windows::Foundation::Uri{nullptr});
        authLink.Visibility(visible(hasLink));
        finish.Visibility(visible(hasLink));
        callback.Visibility(visible(hasLink));
        choices.Visibility(visible(state.connected));
        for (const auto& check : checks) check.second.IsEnabled(!state.busy);
        controls.Visibility(visible(state.connected));
        apply.IsEnabled(!state.busy && !checks.empty());
        refresh.IsEnabled(!state.busy);
        disconnect.IsEnabled(!state.busy);
        authorize.IsEnabled(!state.busy);
        finish.IsEnabled(!state.busy);
    }

    void Localize()
    {
        heading.Text(L("settings.calendar.feishu"));
        for (std::size_t index = 0; index < FeishuSetupSteps.size(); ++index)
        {
            setupLinks[index].Content(winrt::box_value(L(FeishuSetupSteps[index].link)));
            setupDescriptions[index].Text(L(FeishuSetupSteps[index].description));
        }
        appId.Header(winrt::box_value(L"App ID"));
        secret.Header(winrt::box_value(L"App Secret"));
        redirect.Header(winrt::box_value(L("settings.calendar.feishuRedirect")));
        taskAccess.Content(winrt::box_value(L("settings.calendar.feishuAuthorizeTasks")));
        callback.Header(winrt::box_value(L("settings.calendar.feishuCallback")));
        authorize.Content(winrt::box_value(L("settings.calendar.feishuAuthorize")));
        authLink.Content(winrt::box_value(L("settings.calendar.feishuOpenAuthorization")));
        finish.Content(winrt::box_value(L("settings.calendar.feishuFinish")));
        disconnect.Content(winrt::box_value(L("settings.calendar.feishuDisconnect")));
        apply.Content(winrt::box_value(L("app.settings.apply")));
        refresh.Content(winrt::box_value(L("settings.calendar.refresh")));
        extras->Localize();
        Render();
    }
};

FeishuCalendarPresenter::FeishuCalendarPresenter(const mux::Style& style, Localizer localize, Snapshot snapshot, Submit submit)
    : impl_(std::make_unique<Impl>(style, std::move(localize), std::move(snapshot), std::move(submit))) {}
FeishuCalendarPresenter::~FeishuCalendarPresenter() = default;
mux::FrameworkElement FeishuCalendarPresenter::Content() const { return impl_->root; }
mux::FrameworkElement FeishuCalendarPresenter::FocusTarget() const { return impl_->connect; }
void FeishuCalendarPresenter::Refresh() { impl_->Refresh(); }
void FeishuCalendarPresenter::Localize() { impl_->Localize(); }
}
