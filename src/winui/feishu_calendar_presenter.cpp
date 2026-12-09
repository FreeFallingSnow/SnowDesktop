#include "pch.h"
#include "feishu_calendar_presenter.h"
#include "feishu_extras_presenter.h"

#include "common/utils.h"
#include "settings_presenter_controls.h"

#include <qrcodegen.hpp>
#include <algorithm>
#include <array>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Foundation.h>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using calendar::FeishuAction;
using calendar::FeishuCommand;
using calendar::FeishuDeviceStep;
using calendar::FeishuRegion;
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

mux::Media::Imaging::WriteableBitmap AuthorizationQr(const std::wstring& url)
{
    const auto text = WideToUtf8(url);
    const auto qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    constexpr int QuietZone = 4;
    constexpr int ModulePixels = 4;
    const int side = (qr.getSize() + 2 * QuietZone) * ModulePixels;
    mux::Media::Imaging::WriteableBitmap bitmap(side, side);
    auto* pixel = bitmap.PixelBuffer().data();
    for (int y = 0; y < side; ++y)
    {
        for (int x = 0; x < side; ++x)
        {
            const std::uint8_t shade = qr.getModule(x / ModulePixels - QuietZone, y / ModulePixels - QuietZone) ? 0 : 255;
            *pixel++ = shade;
            *pixel++ = shade;
            *pixel++ = shade;
            *pixel++ = 255;
        }
    }
    bitmap.Invalidate();
    return bitmap;
}
}

struct FeishuCalendarPresenter::Impl
{
    Localizer localize;
    Snapshot snapshot;
    Submit submit;
    calendar::FeishuSnapshot state;
    muxc::StackPanel root, form, choices, controls;
    muxc::StackPanel serviceButtons, devicePanel, manualForm;
    muxc::TextBlock heading{nullptr}, deviceDescription, deviceStatus;
    muxc::Expander manual;
    muxc::Image deviceQr;
    std::array<muxc::HyperlinkButton, FeishuSetupSteps.size()> setupLinks;
    std::array<muxc::TextBlock, FeishuSetupSteps.size()> setupDescriptions;
    muxc::TextBox appId, redirect;
    muxc::PasswordBox secret, callback;
    muxc::CheckBox taskAccess;
    muxc::HyperlinkButton connect, authLink, deviceLink;
    muxc::Button scanFeishu, scanLark, cancelDevice, authorize, finish, apply, refresh, disconnect;
    muxc::InfoBar feedback;
    std::vector<std::pair<std::string, muxc::CheckBox>> checks;
    bool formOpen = false;
    bool manualConnecting = false;
    std::wstring qrUrl;
    std::unique_ptr<FeishuExtrasPresenter> extras;

    Impl(const mux::Style& style, Localizer labels, Snapshot read, Submit write)
        : localize(std::move(labels)), snapshot(std::move(read)), submit(std::move(write))
    {
        root.Spacing(8);
        form.Spacing(8);
        manualForm.Spacing(8);
        devicePanel.Spacing(8);
        serviceButtons.Spacing(8);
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
            manualForm.Children().Append(step);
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
        deviceDescription.TextWrapping(mux::TextWrapping::Wrap);
        deviceStatus.TextWrapping(mux::TextWrapping::Wrap);
        deviceQr.Width(224);
        deviceQr.Height(224);
        deviceQr.HorizontalAlignment(mux::HorizontalAlignment::Left);
        deviceLink.HorizontalAlignment(mux::HorizontalAlignment::Left);
        serviceButtons.Children().Append(scanFeishu);
        serviceButtons.Children().Append(scanLark);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{deviceStatus, deviceQr, deviceLink, cancelDevice})
            devicePanel.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 7>{
            appId, secret, redirect, authorize, authLink, callback, finish})
            manualForm.Children().Append(item);
        manual.Content(manualForm);
        manual.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        presenter_controls::StyleInlineSettingsExpander(manual);
        for (const mux::UIElement& item : std::array<mux::UIElement, 5>{
            deviceDescription, taskAccess, serviceButtons, devicePanel, manual})
            form.Children().Append(item);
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
        scanFeishu.Click([this](const auto&, const auto&) { BeginDevice(FeishuRegion::Feishu); });
        scanLark.Click([this](const auto&, const auto&) { BeginDevice(FeishuRegion::Lark); });
        cancelDevice.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::CancelDevice;
            Send(std::move(command));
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
            if (Send(std::move(command)))
            {
                manualConnecting = true;
                callback.Password(L"");
            }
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

    void BeginDevice(FeishuRegion region)
    {
        FeishuCommand command;
        command.action = FeishuAction::BeginDevice;
        command.region = region;
        command.authorizeTasks = taskAccess.IsChecked() && taskAccess.IsChecked().Value();
        if (Send(std::move(command))) manual.IsExpanded(false);
    }

    void Feedback(FeishuResult result, int code, bool authorizationInput = false)
    {
        if (result == FeishuResult::Ready || result == FeishuResult::DeviceCancelled)
        {
            feedback.IsOpen(false);
            return;
        }
        const auto key = result == FeishuResult::Busy ? "settings.calendar.subscriptionPending" :
            result == FeishuResult::DeviceFailed ? "settings.calendar.feishuDeviceFailed" :
            result == FeishuResult::DeviceDenied ? "settings.calendar.feishuDeviceDenied" :
            result == FeishuResult::DeviceExpired ? "settings.calendar.feishuDeviceExpired" :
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
            const bool deviceConnecting = state.deviceStep != FeishuDeviceStep::None;
            if (current->connected && (!state.connected || ((deviceConnecting || manualConnecting) &&
                !current->busy && current->result == FeishuResult::Ready)))
                formOpen = false;
            if (!current->busy) manualConnecting = false;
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
            Feedback(state.deviceStep != FeishuDeviceStep::None ? FeishuResult::Ready :
                state.busy ? FeishuResult::Busy : state.result, state.busy ? 0 : state.errorCode);
        }
        catch (...)
        {
            Feedback(FeishuResult::Unavailable, 0);
        }
    }

    void Render()
    {
        const auto visible = [](bool value) { return value ? mux::Visibility::Visible : mux::Visibility::Collapsed; };
        const bool device = state.deviceStep != FeishuDeviceStep::None;
        connect.Content(winrt::box_value(L(state.connected ?
            "settings.calendar.feishuReconnect" : "controlCenter.connect")));
        connect.IsEnabled(!state.busy);
        form.Visibility(visible(formOpen || device));
        taskAccess.IsEnabled(!state.busy);
        serviceButtons.Visibility(visible(!device));
        scanFeishu.IsEnabled(!state.busy);
        scanLark.IsEnabled(!state.busy);
        manual.Visibility(visible(!device));
        manual.IsHitTestVisible(!state.busy);
        const bool hasLink = !device && !state.authorizationUrl.empty();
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
        RenderDevice();
    }

    void RenderDevice()
    {
        const auto step = state.deviceStep;
        const bool showPrompt = step == FeishuDeviceStep::Register || step == FeishuDeviceStep::Authorize;
        devicePanel.Visibility(step == FeishuDeviceStep::None ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        deviceStatus.Text(L(step == FeishuDeviceStep::Register ? "settings.calendar.feishuDeviceRegister" :
            step == FeishuDeviceStep::Authorize ? "settings.calendar.feishuDeviceAuthorize" :
            "settings.calendar.feishuDevicePreparing"));
        const auto url = showPrompt ? state.authorizationUrl : std::wstring{};
        if (qrUrl != url)
        {
            qrUrl = url;
            deviceQr.Source(nullptr);
            deviceLink.NavigateUri(url.empty() ? winrt::Windows::Foundation::Uri{nullptr} :
                winrt::Windows::Foundation::Uri(url));
            if (!url.empty())
            {
                try { deviceQr.Source(AuthorizationQr(url)); }
                catch (const qrcodegen::data_too_long&) {}
            }
        }
        deviceQr.Visibility(deviceQr.Source() ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        deviceLink.Visibility(url.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible);
    }

    void Localize()
    {
        heading.Text(L("settings.calendar.feishuLark"));
        deviceDescription.Text(L("settings.calendar.feishuDeviceSetup"));
        scanFeishu.Content(winrt::box_value(L("settings.calendar.feishuConnect")));
        scanLark.Content(winrt::box_value(L("settings.calendar.feishuConnectLark")));
        deviceLink.Content(winrt::box_value(L("settings.calendar.feishuOpenAuthorization")));
        cancelDevice.Content(winrt::box_value(L("settings.dialog.cancel")));
        manual.Header(winrt::box_value(L("settings.calendar.feishuManualConnect")));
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
