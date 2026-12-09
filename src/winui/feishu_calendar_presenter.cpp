#include "pch.h"
#include "feishu_calendar_presenter.h"
#include "feishu_extras_presenter.h"

#include "common/utils.h"
#include "settings_presenter_controls.h"

#include <algorithm>
#include <array>
#include <qrcodegen.hpp>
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

mux::Visibility Visible(bool value)
{
    return value ? mux::Visibility::Visible : mux::Visibility::Collapsed;
}
}

struct FeishuCalendarPresenter::Impl
{
    Localizer localize;
    Snapshot snapshot;
    Submit submit;
    calendar::FeishuSnapshot state;
    muxc::StackPanel root, form, calendarPanel, serviceButtons, devicePanel, choices;
    presenter_controls::SettingRow heading;
    muxc::TextBlock calendarStatus, deviceDescription, deviceStatus;
    muxc::CheckBox newTenant;
    muxc::Image deviceQr;
    muxc::HyperlinkButton connect, deviceLink;
    muxc::Button refresh, accountMenu, scanFeishu, scanLark, cancelDevice, apply;
    muxc::MenuFlyoutItem reconnect, disconnect;
    muxc::InfoBar feedback;
    std::vector<std::pair<std::string, muxc::CheckBox>> checks;
    bool formOpen = false;
    std::wstring qrUrl;
    std::unique_ptr<FeishuExtrasPresenter> extras;

    Impl(const mux::Style& style, Localizer labels, Snapshot read, Submit write)
        : localize(std::move(labels)), snapshot(std::move(read)), submit(std::move(write))
    {
        root.Spacing(8);
        form.Spacing(8);
        calendarPanel.Spacing(8);
        choices.Spacing(2);
        devicePanel.Spacing(8);
        serviceButtons.Spacing(8);
        serviceButtons.Orientation(muxc::Orientation::Horizontal);
        muxc::Border card;
        muxc::StackPanel cardContent;
        cardContent.Spacing(12);
        presenter_controls::InitializeSettingsGroup(card, nullptr, cardContent, style, true);
        root.Children().Append(card);

        muxc::StackPanel accountActions;
        accountActions.Orientation(muxc::Orientation::Horizontal);
        accountActions.Spacing(4);
        presenter_controls::ConfigureSettingsHeadingLink(connect);
        const auto styleKey = winrt::box_value(L"SubtleButtonStyle");
        const auto resources = mux::Application::Current().Resources();
        for (const auto& button : {refresh, accountMenu})
        {
            if (resources.HasKey(styleKey)) button.Style(resources.Lookup(styleKey).as<mux::Style>());
            button.Width(36);
            button.Height(36);
            button.Padding({0});
        }
        refresh.Content(muxc::SymbolIcon(muxc::Symbol::Refresh));
        accountMenu.Content(muxc::SymbolIcon(muxc::Symbol::More));
        muxc::MenuFlyout menu;
        menu.Items().Append(reconnect);
        menu.Items().Append(disconnect);
        accountMenu.Flyout(menu);
        accountActions.Children().Append(connect);
        accountActions.Children().Append(refresh);
        accountActions.Children().Append(accountMenu);
        heading.Initialize(accountActions, 0.0);
        heading.SetCompactEditor();
        heading.SetControlAlignment(mux::HorizontalAlignment::Right);
        presenter_controls::StyleSettingsSectionHeading(heading.label);
        cardContent.Children().Append(heading.root);

        for (const auto& block : {calendarStatus, deviceDescription, deviceStatus})
            block.TextWrapping(mux::TextWrapping::Wrap);
        deviceQr.Width(224);
        deviceQr.Height(224);
        deviceQr.HorizontalAlignment(mux::HorizontalAlignment::Left);
        deviceLink.HorizontalAlignment(mux::HorizontalAlignment::Left);
        serviceButtons.Children().Append(scanFeishu);
        serviceButtons.Children().Append(scanLark);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{deviceStatus, deviceQr, deviceLink, cancelDevice})
            devicePanel.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{deviceDescription, newTenant, serviceButtons, devicePanel})
            form.Children().Append(item);
        cardContent.Children().Append(form);

        calendarPanel.Children().Append(calendarStatus);
        calendarPanel.Children().Append(choices);
        apply.HorizontalAlignment(mux::HorizontalAlignment::Left);
        calendarPanel.Children().Append(apply);
        cardContent.Children().Append(calendarPanel);
        feedback.IsClosable(false);
        presenter_controls::BindInfoBarVisibility(feedback);
        cardContent.Children().Append(feedback);

        extras = std::make_unique<FeishuExtrasPresenter>(localize, [this](calendar::FeishuExtraCommand command) {
            FeishuCommand request;
            request.action = FeishuAction::Extra;
            request.extra = std::move(command);
            return Send(std::move(request));
        });
        root.Children().Append(extras->Content());
        extras->Update(state);

        const auto toggleConnectionForm = [this](const auto&, const auto&) {
            formOpen = !formOpen;
            newTenant.IsChecked(false);
            Render();
        };
        connect.Click(toggleConnectionForm);
        reconnect.Click(toggleConnectionForm);
        scanFeishu.Click([this](const auto&, const auto&) { BeginDevice(FeishuRegion::Feishu); });
        scanLark.Click([this](const auto&, const auto&) { BeginDevice(FeishuRegion::Lark); });
        cancelDevice.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::CancelDevice;
            Send(std::move(command));
        });
        apply.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::SelectCalendars;
            command.date = state.date;
            for (const auto& [id, box] : checks)
                if (Checked(box)) command.selected.push_back(id);
            Send(std::move(command));
        });
        refresh.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.date = state.date;
            Send(std::move(command));
        });
        disconnect.Click([this](const auto&, const auto&) {
            FeishuCommand command;
            command.action = FeishuAction::Disconnect;
            Send(std::move(command));
        });
        Localize();
    }

    std::wstring L(std::string_view key) const { return localize(key); }

    static bool Checked(const muxc::CheckBox& box)
    {
        const auto checked = box.IsChecked();
        return checked && checked.Value();
    }

    void BeginDevice(FeishuRegion region)
    {
        FeishuCommand command;
        command.action = FeishuAction::BeginDevice;
        command.region = region;
        command.newTenant = Checked(newTenant);
        Send(std::move(command));
    }

    void Feedback(FeishuResult result, int code, const std::vector<calendar::FeishuCalendarInfo>& failedCalendars = {})
    {
        if (result == FeishuResult::Ready || result == FeishuResult::DeviceCancelled)
        {
            feedback.IsOpen(false);
            return;
        }
        const auto key = !failedCalendars.empty() ? "settings.calendar.feishuRefreshFailedCalendars" :
            result == FeishuResult::Busy ? "settings.calendar.subscriptionPending" :
            result == FeishuResult::DeviceFailed ? "settings.calendar.feishuDeviceFailed" :
            result == FeishuResult::DeviceDenied ? "settings.calendar.feishuDeviceDenied" :
            result == FeishuResult::DeviceExpired ? "settings.calendar.feishuDeviceExpired" :
            result == FeishuResult::Unauthorized ? "settings.calendar.feishuPermissionError" :
            result == FeishuResult::LocalRetained ? "settings.calendar.feishuLocalRetained" :
            "settings.calendar.failed";
        feedback.Severity(result == FeishuResult::Busy ? muxc::InfoBarSeverity::Informational :
            muxc::InfoBarSeverity::Warning);
        auto message = L(key);
        if (!failedCalendars.empty())
            for (const auto& calendar : failedCalendars) message += L"\n" + Utf8ToWide(calendar.name);
        else if (code > 0)
            message += L" (" + std::to_wstring(code) + L")";
        feedback.Message(message);
        feedback.IsOpen(true);
    }

    bool Send(FeishuCommand command)
    {
        try
        {
            const auto result = submit(std::move(command));
            Feedback(result, 0);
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

    void UpdateSave()
    {
        const bool dirty = std::ranges::any_of(checks, [&](const auto& entry) {
            return Checked(entry.second) != (std::ranges::find(state.selected, entry.first) != state.selected.end());
        });
        apply.Visibility(Visible(dirty));
        apply.IsEnabled(!state.busy && dirty);
    }

    void Refresh()
    {
        try
        {
            auto current = snapshot(state.revision);
            if (!current) return;
            const bool rebuild = current->calendars != state.calendars || current->selected != state.selected;
            if ((current->connected && !state.connected) || (state.deviceStep != FeishuDeviceStep::None &&
                !current->busy && (current->result == FeishuResult::Ready ||
                    (current->connected && !current->failedCalendars.empty()))))
                formOpen = false;
            state = std::move(*current);
            if (rebuild)
            {
                choices.Children().Clear();
                checks.clear();
                for (const auto& item : state.calendars)
                {
                    muxc::CheckBox box;
                    muxc::TextBlock label;
                    label.Text(Utf8ToWide(item.name));
                    label.TextWrapping(mux::TextWrapping::Wrap);
                    mux::Automation::AutomationProperties::SetName(box, label.Text());
                    box.Content(label);
                    box.IsChecked(std::ranges::find(state.selected, item.id) != state.selected.end());
                    box.Checked([this](const auto&, const auto&) { UpdateSave(); });
                    box.Unchecked([this](const auto&, const auto&) { UpdateSave(); });
                    choices.Children().Append(box);
                    checks.emplace_back(item.id, box);
                }
            }
            Render();
            extras->Update(state);
            if (state.deviceStep != FeishuDeviceStep::None) Feedback(FeishuResult::Ready, 0);
            else if (state.busy) Feedback(FeishuResult::Busy, 0);
            else Feedback(state.result, state.errorCode, state.failedCalendars);
        }
        catch (...)
        {
            Feedback(FeishuResult::Unavailable, 0);
        }
    }

    void Render()
    {
        const auto device = state.deviceStep != FeishuDeviceStep::None;
        heading.SetText(state.connected
                ? (state.region == FeishuRegion::Lark ? L"Lark" : L("settings.calendar.feishu"))
                : L("settings.calendar.feishuLark"),
            state.connected ? L("controlCenter.connected") : std::wstring{});
        connect.Visibility(Visible(!state.connected));
        connect.IsEnabled(!state.busy);
        refresh.Visibility(Visible(state.connected));
        accountMenu.Visibility(Visible(state.connected));
        accountMenu.IsEnabled(!state.busy);
        form.Visibility(Visible(formOpen || device));
        deviceDescription.Visibility(Visible(!device));
        newTenant.Visibility(Visible(!device));
        newTenant.IsEnabled(!state.busy);
        serviceButtons.Visibility(Visible(!device));
        scanFeishu.IsEnabled(!state.busy);
        scanLark.IsEnabled(!state.busy);
        calendarPanel.Visibility(Visible(state.connected && !device));
        refresh.IsEnabled(!state.busy);
        for (const auto& check : checks) check.second.IsEnabled(!state.busy);
        calendarStatus.Visibility(Visible(checks.empty() && !state.busy && state.result == FeishuResult::Ready));
        UpdateSave();
        RenderDevice();
    }

    void RenderDevice()
    {
        const auto step = state.deviceStep;
        const bool showPrompt = step == FeishuDeviceStep::Register || step == FeishuDeviceStep::Authorize;
        devicePanel.Visibility(Visible(step != FeishuDeviceStep::None));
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
        deviceQr.Visibility(Visible(deviceQr.Source() != nullptr));
        deviceLink.Visibility(Visible(!url.empty()));
    }

    void Localize()
    {
        mux::Automation::AutomationProperties::SetName(choices, L("settings.calendar.feishuCalendars"));
        mux::Automation::AutomationProperties::SetHelpText(choices, L("settings.calendar.feishuCalendarPick"));
        calendarStatus.Text(L("settings.calendar.feishuCalendarEmpty"));
        connect.Content(winrt::box_value(L("controlCenter.connect")));
        deviceDescription.Text(L("settings.calendar.feishuDeviceSetup"));
        newTenant.Content(winrt::box_value(L("settings.calendar.feishuNewTenant")));
        scanFeishu.Content(winrt::box_value(L("settings.calendar.feishuConnect")));
        scanLark.Content(winrt::box_value(L("settings.calendar.feishuConnectLark")));
        deviceLink.Content(winrt::box_value(L("settings.calendar.feishuOpenAuthorization")));
        cancelDevice.Content(winrt::box_value(L("settings.dialog.cancel")));
        reconnect.Text(L("settings.calendar.feishuSwitchAccount"));
        disconnect.Text(L("controlCenter.disconnect"));
        apply.Content(winrt::box_value(L("settings.calendar.feishuSaveCalendars")));
        for (const auto& [button, label] : std::array{
            std::pair{refresh, L("settings.calendar.feishuRefreshCalendars")},
            std::pair{accountMenu, L("settings.contextMenu.more")}})
        {
            mux::Automation::AutomationProperties::SetName(button, label);
            muxc::ToolTipService::SetToolTip(button, winrt::box_value(label));
        }
        extras->Localize();
        Render();
    }
};

FeishuCalendarPresenter::FeishuCalendarPresenter(const mux::Style& style, Localizer localize, Snapshot snapshot, Submit submit)
    : impl_(std::make_unique<Impl>(style, std::move(localize), std::move(snapshot), std::move(submit))) {}
FeishuCalendarPresenter::~FeishuCalendarPresenter() = default;
mux::FrameworkElement FeishuCalendarPresenter::Content() const { return impl_->root; }
mux::FrameworkElement FeishuCalendarPresenter::FocusTarget() const
{
    if (impl_->state.connected) return impl_->accountMenu;
    return impl_->connect;
}
void FeishuCalendarPresenter::Refresh() { impl_->Refresh(); }
void FeishuCalendarPresenter::Localize() { impl_->Localize(); }
}
