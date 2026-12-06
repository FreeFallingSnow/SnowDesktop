#include "pch.h"
#include "screen_time_page_presenter.h"

#include "data/data_paths.h"
#include "settings/settings_controller_interface.h"
#include "settings_presenter_controls.h"
#include "system/calendar/calendar_service.h"
#include "system/screen_time/screen_time_tracker.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Storage.Streams.h>

namespace snowdesktop::winui
{

ScreenTimePageActions MakeScreenTimePageActions(
    ScreenTimePageActions::CommitGeneral commitGeneral,
    std::function<ISettingsController*()> currentController,
    std::function<void(const SettingsActionResult&)> showResult)
{
    return {
        std::move(commitGeneral),
        [currentController = std::move(currentController), showResult = std::move(showResult)](
            std::uint64_t generation) {
            auto* controller = currentController();
            if (!controller || !controller->IsGenerationCurrent(generation))
                return false;
            SettingsHostActions::Request request;
            request.action = SettingsHostActions::Action::ClearScreenTime;
            const auto result = controller->InvokeHostAction(request);
            showResult(result);
            return result.Succeeded();
        }
    };
}

namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = mux::Controls;
namespace muxa = mux::Automation;
namespace muxmi = mux::Media::Imaging;
namespace wf = winrt::Windows::Foundation;
namespace wg = winrt::Windows::Globalization;

namespace
{
std::wstring Format(std::wstring pattern, std::wstring_view first,
    std::wstring_view second = {})
{
    const auto replace = [&](std::wstring_view token, std::wstring_view value) {
        for (auto at = pattern.find(token); at != std::wstring::npos;
            at = pattern.find(token, at))
        {
            pattern.replace(at, token.size(), value);
            at += value.size();
        }
    };
    replace(L"{0}", first);
    replace(L"{1}", second);
    return pattern;
}

std::wstring Duration(const std::function<std::wstring(std::string_view)>& text,
    std::int64_t seconds)
{
    if (seconds < 0) seconds = 0;
    const auto hours = seconds / 3600;
    const auto minutes = (seconds % 3600) / 60;
    if (hours > 0)
    {
        return Format(text("settings.screenTime.duration"),
            std::to_wstring(hours), std::to_wstring(minutes));
    }
    if (seconds < 60)
    {
        return Format(text("settings.screenTime.durationSeconds"),
            std::to_wstring(seconds));
    }
    return Format(text("settings.screenTime.durationMinutes"),
        std::to_wstring(minutes));
}

mux::Style BorderFillStyle(std::wstring_view brush)
{
    return mux::Markup::XamlReader::Load(
        L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' "
        L"TargetType='Border'><Setter Property='Background' Value='{ThemeResource "
        + std::wstring(brush) + L"}'/></Style>").as<mux::Style>();
}

void AddColumn(const muxc::Grid& grid, double weight)
{
    muxc::ColumnDefinition column;
    column.Width(weight == 0 ? mux::GridLengthHelper::Auto() :
        mux::GridLengthHelper::FromValueAndType(weight, mux::GridUnitType::Star));
    grid.ColumnDefinitions().Append(column);
}

muxc::TextBlock SmallLabel(const std::wstring& value)
{
    muxc::TextBlock label;
    label.Text(value);
    label.FontSize(12);
    label.Opacity(0.75);
    return label;
}

muxc::TextBlock SectionTitle()
{
    muxc::TextBlock title;
    presenter_controls::StyleSettingsSectionHeading(title);
    return title;
}

mux::FrameworkElement UsageTrack(std::int64_t seconds, std::int64_t peak,
    const mux::Style& accent, const mux::Style& line)
{
    muxc::Grid track;
    track.Height(5);
    track.VerticalAlignment(mux::VerticalAlignment::Center);
    const auto fraction = std::clamp(static_cast<double>(seconds) / peak, 0.0, 1.0);
    AddColumn(track, fraction);
    AddColumn(track, 1 - fraction);
    muxc::Border background;
    background.Style(line);
    background.CornerRadius({2});
    muxc::Grid::SetColumnSpan(background, 2);
    track.Children().Append(background);
    if (seconds > 0 && peak > 0)
    {
        muxc::Border fill;
        fill.Style(accent);
        fill.CornerRadius({2});
        track.Children().Append(fill);
    }
    return track;
}

std::wstring HourLabel(int hour)
{
    return (hour < 10 ? L"0" : L"") + std::to_wstring(hour) + L":00";
}

std::optional<wf::DateTime> PickerDate(const std::string& date)
{
    const auto info = calendar::CalendarService::GetDateInfo(date);
    if (!info) return std::nullopt;

    wg::Calendar local;
    local.ChangeCalendarSystem(L"GregorianCalendar");
    local.ChangeClock(L"24HourClock");
    local.Day(1);
    local.Year(info->year);
    local.Month(info->month);
    local.Day(info->day);
    local.Hour(12);
    local.Minute(0);
    local.Second(0);
    local.Nanosecond(0);
    return local.GetDateTime();
}

std::string DateKey(wf::DateTime value)
{
    wg::Calendar local;
    local.ChangeCalendarSystem(L"GregorianCalendar");
    local.SetDateTime(value);
    char date[16]{};
    std::snprintf(date, sizeof(date), "%04d-%02d-%02d",
        local.Year(), local.Month(), local.Day());
    return date;
}

mux::UIElement UsageChart(const std::vector<std::int64_t>& values,
    const std::vector<std::wstring>& dates,
    const std::function<std::wstring(std::string_view)>& text,
    const mux::Style& accent, const mux::Style& line)
{
    constexpr double plotHeight = 104.0;
    const bool hourly = dates.empty();
    const auto peak = *std::max_element(values.begin(), values.end());
    // Round the weekly ceiling in two steps. The hourly scale stays at one hour
    // unless a local clock change puts more than an hour in the same bucket.
    const std::int64_t step = hourly ? 3600 : (peak > 3600 ? 7200 : 3600);
    const auto ceiling = std::max(step, (peak + step - 1) / step * step);

    muxc::Grid chart;
    chart.ColumnSpacing(8);
    chart.RowSpacing(4);
    AddColumn(chart, 1);
    AddColumn(chart, 0);
    for (int row = 0; row < 2; ++row)
    {
        muxc::RowDefinition definition;
        definition.Height(mux::GridLengthHelper::Auto());
        chart.RowDefinitions().Append(definition);
    }

    muxc::Grid plot;
    plot.Height(plotHeight);
    muxc::Grid labels;
    muxc::Grid::SetRow(labels, 1);
    const auto count = static_cast<int>(values.size());
    for (int index = 0; index < count; ++index)
    {
        AddColumn(plot, 1);
        AddColumn(labels, 1);
    }
    chart.Children().Append(plot);
    chart.Children().Append(labels);

    muxc::Grid scale;
    muxc::Grid::SetColumn(scale, 1);
    chart.Children().Append(scale);
    const mux::VerticalAlignment positions[]{
        mux::VerticalAlignment::Top, mux::VerticalAlignment::Center,
        mux::VerticalAlignment::Bottom};
    for (int index = 0; index < 3; ++index)
    {
        muxc::Border rule;
        rule.Style(line);
        rule.Height(1);
        rule.VerticalAlignment(positions[index]);
        muxc::Grid::SetColumnSpan(rule, count);
        plot.Children().Append(rule);
        const auto value = index == 0 ? ceiling : ceiling / 2;
        auto tick = SmallLabel(index == 2 ? L"0" : hourly ?
            Format(text("settings.screenTime.durationMinutes"), std::to_wstring(value / 60)) :
            Duration(text, value));
        tick.VerticalAlignment(positions[index]);
        tick.HorizontalAlignment(mux::HorizontalAlignment::Right);
        scale.Children().Append(tick);
    }

    for (int index = 0; index < count; ++index)
    {
        const auto value = values[static_cast<std::size_t>(index)];
        if (!hourly || index % 6 == 0)
        {
            auto label = SmallLabel(hourly ? HourLabel(index) :
                dates[static_cast<std::size_t>(index)].substr(5));
            label.HorizontalAlignment(hourly ? mux::HorizontalAlignment::Left :
                mux::HorizontalAlignment::Center);
            if (hourly) muxc::Grid::SetColumnSpan(label, 4);
            muxc::Grid::SetColumn(label, index);
            labels.Children().Append(label);
        }
        if (value <= 0) continue;
        muxc::Border bar;
        bar.Style(accent);
        bar.Height(std::max(1.0, plotHeight * static_cast<double>(value) / ceiling));
        bar.VerticalAlignment(mux::VerticalAlignment::Bottom);
        bar.MaxWidth(hourly ? 24 : 48);
        bar.Margin({2, 0, 2, 0});
        bar.CornerRadius({3, 3, 0, 0});
        const auto detail = (hourly ? HourLabel(index) + L"–" + HourLabel(index + 1) :
            dates[static_cast<std::size_t>(index)]) + L"  ·  " + Duration(text, value);
        muxc::ToolTipService::SetToolTip(bar, winrt::box_value(detail));
        muxa::AutomationProperties::SetName(bar, detail);
        muxc::Grid::SetColumn(bar, index);
        plot.Children().Append(bar);
    }
    if (hourly)
    {
        auto end = SmallLabel(HourLabel(24));
        end.HorizontalAlignment(mux::HorizontalAlignment::Right);
        muxc::Grid::SetColumn(end, count - 4);
        muxc::Grid::SetColumnSpan(end, 4);
        labels.Children().Append(end);
    }
    return chart;
}

std::wstring Widen(std::string_view value)
{
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring text(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), text.data(), size);
    return text;
}

struct AppIconImages
{
    muxmi::WriteableBitmap original{nullptr};
    muxmi::WriteableBitmap alternate{nullptr};
    mux::ElementTheme alternateTheme = mux::ElementTheme::Default;
};

// Classify the nearly opaque core of a premultiplied BGRA glyph. Shell
// extraction and resampling can darken the partially transparent edges.
mux::ElementTheme LowContrastTheme(const screen_time::AppIcon& icon)
{
    bool light = true;
    bool dark = true;
    bool hasInk = false;
    std::size_t transparent = 0;
    const auto& pixels = icon.bgraPremultiplied;
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
    {
        const int alpha = pixels[i + 3];
        if (alpha < 16) ++transparent;
        if (alpha < 48) continue;
        const auto [minimum, maximum] = std::minmax({pixels[i], pixels[i + 1], pixels[i + 2]});
        if ((maximum - minimum) * 255 > 20 * alpha)
            return mux::ElementTheme::Default;
        if (alpha < 240) continue;
        hasInk = true;
        light = light && minimum * 255 >= 235 * alpha;
        dark = dark && maximum * 255 <= 20 * alpha;
        if (!light && !dark) return mux::ElementTheme::Default;
    }
    // Keep full-color artwork and opaque plates in their original colors.
    if (!hasInk || transparent * 16 < pixels.size() / 4)
        return mux::ElementTheme::Default;
    return light ? mux::ElementTheme::Light : mux::ElementTheme::Dark;
}

muxmi::WriteableBitmap AppIconBitmap(const screen_time::AppIcon& pixels, int tint = -1)
{
    const auto& source = pixels.bgraPremultiplied;
    if (!pixels.width || !pixels.height ||
        source.size() != static_cast<std::size_t>(pixels.width) * pixels.height * 4)
        return nullptr;
    muxmi::WriteableBitmap bitmap(static_cast<int>(pixels.width), static_cast<int>(pixels.height));
    const auto buffer = bitmap.PixelBuffer();
    if (buffer.Capacity() < source.size()) return nullptr;
    auto* target = buffer.data();
    if (tint < 0)
        std::memcpy(target, source.data(), source.size());
    else
    {
        for (std::size_t i = 0; i < source.size(); i += 4)
        {
            const auto alpha = source[i + 3];
            const auto color = static_cast<std::uint8_t>((tint * alpha + 127) / 255);
            target[i] = target[i + 1] = target[i + 2] = color;
            target[i + 3] = alpha;
        }
    }
    bitmap.Invalidate();
    return bitmap;
}
}

struct ScreenTimePagePresenter::Impl : std::enable_shared_from_this<Impl>
{
    static constexpr std::size_t kAppPageSize = 30;

    LocalizeCallback localize;
    ScreenTimePageActions actions;
    mux::Style cardStyle{nullptr};
    mux::Style accentStyle{nullptr};
    mux::Style dividerStyle{nullptr};
    muxc::StackPanel root{nullptr};
    muxc::TextBlock trackingTitle{nullptr};
    muxc::TextBlock overviewTitle{nullptr};
    muxc::TextBlock appsTitle{nullptr};
    muxc::TextBlock paused{nullptr};
    muxc::TextBlock total{nullptr};
    muxc::TextBlock weekCaption{nullptr};
    muxc::CalendarDatePicker dayPicker{nullptr};
    muxc::Border chartHost{nullptr};
    muxc::Border appsHost{nullptr};
    muxc::ToggleSwitch enabled{nullptr};
    muxc::Button clear{nullptr};
    muxc::Button moreApps{nullptr};
    muxc::ContentDialog clearDialog{nullptr};
    muxc::SelectorBar range{nullptr};
    muxc::SelectorBarItem dayItem{nullptr};
    muxc::SelectorBarItem weekItem{nullptr};
    presenter_controls::SettingRow enabledRow;
    presenter_controls::SettingRow clearRow;
    mux::DispatcherTimer timer{nullptr};
    std::uint64_t generation = 0;
    bool enabledValue = true;
    bool week = false;
    std::string selectedDate;
    winrt::event_token dayChanged;
    bool active = false;
    bool closed = false;
    bool updating = false;
    bool handlersBound = false;
    std::size_t visibleApps = kAppPageSize;
    std::map<std::string, AppIconImages> appImages;
    std::map<std::string, muxc::Border> appIconSlots;
    winrt::event_token toggled;
    winrt::event_token cleared;
    winrt::event_token ranged;
    winrt::event_token ticked;
    winrt::event_token moreClicked;
    winrt::event_token iconThemeChanged;

    std::wstring L(std::string_view key) const
    {
        return localize ? localize(key) : std::wstring{};
    }

    void Build()
    {
        root = muxc::StackPanel{};
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        accentStyle = BorderFillStyle(L"AccentFillColorDefaultBrush");
        dividerStyle = BorderFillStyle(L"DividerStrokeColorDefaultBrush");

        muxc::StackPanel body;
        body.Spacing(0);

        enabled = muxc::ToggleSwitch{};
        enabledRow.Initialize(enabled);
        body.Children().Append(enabledRow.root);

        muxc::Border card;
        trackingTitle = muxc::TextBlock{};
        presenter_controls::InitializeSettingsGroup(
            card, trackingTitle, body, cardStyle);
        presenter_controls::UpdateSettingsSubrows(body, 0);
        root.Children().Append(card);

        muxc::StackPanel overview;
        overview.Spacing(8);
        muxc::Grid header;
        header.ColumnSpacing(8);
        AddColumn(header, 1);
        AddColumn(header, 0);
        overviewTitle = SectionTitle();
        overviewTitle.VerticalAlignment(mux::VerticalAlignment::Center);
        header.Children().Append(overviewTitle);
        range = muxc::SelectorBar{};
        range.Padding({0});
        range.VerticalAlignment(mux::VerticalAlignment::Center);
        dayItem = muxc::SelectorBarItem{};
        weekItem = muxc::SelectorBarItem{};
        for (const auto& item : {dayItem, weekItem})
        {
            item.Padding({12, 5, 12, 3});
            item.MinHeight(32);
            range.Items().Append(item);
        }
        muxc::Grid::SetColumn(range, 1);
        header.Children().Append(range);

        muxc::Grid summary;
        summary.ColumnSpacing(8);
        AddColumn(summary, 1);
        AddColumn(summary, 0);
        total = muxc::TextBlock{};
        total.FontSize(30);
        total.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        total.TextWrapping(mux::TextWrapping::Wrap);
        total.VerticalAlignment(mux::VerticalAlignment::Center);
        summary.Children().Append(total);
        dayPicker = muxc::CalendarDatePicker{};
        dayPicker.CalendarIdentifier(L"GregorianCalendar");
        dayPicker.DateFormat(L"{year.full}-{month.integer(2)}-{day.integer(2)}");
        dayPicker.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::Grid::SetColumn(dayPicker, 1);
        summary.Children().Append(dayPicker);
        weekCaption = SmallLabel(L"");
        weekCaption.Visibility(mux::Visibility::Collapsed);
        weekCaption.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::Grid::SetColumn(weekCaption, 1);
        summary.Children().Append(weekCaption);
        overview.Children().Append(summary);

        paused = SmallLabel(L"");
        paused.TextWrapping(mux::TextWrapping::Wrap);
        overview.Children().Append(paused);
        chartHost = muxc::Border{};
        overview.Children().Append(chartHost);
        muxc::Border overviewCard;
        if (cardStyle) overviewCard.Style(cardStyle);
        overviewCard.Padding({16, 6, 16, 16});
        overviewCard.Child(overview);
        root.Children().Append(presenter_controls::SettingsSection(header, overviewCard));

        muxc::StackPanel apps;
        apps.Spacing(6);
        appsTitle = SectionTitle();
        appsHost = muxc::Border{};
        apps.Children().Append(appsHost);
        moreApps = muxc::Button{};
        moreApps.Visibility(mux::Visibility::Collapsed);
        apps.Children().Append(moreApps);
        muxc::Border appsCard;
        if (cardStyle) appsCard.Style(cardStyle);
        appsCard.Padding({16, 12, 16, 8});
        appsCard.Child(apps);
        muxc::StackPanel reportActions;
        reportActions.Spacing(presenter_controls::kSettingsHeadingGap);
        reportActions.Children().Append(presenter_controls::SettingsSection(appsTitle, appsCard));

        clear = muxc::Button{};
        clearRow.Initialize(clear);
        muxc::StackPanel dataActions;
        dataActions.Children().Append(clearRow.root);
        muxc::Border dataCard;
        presenter_controls::InitializeSettingsGroup(dataCard, nullptr, dataActions, cardStyle);
        presenter_controls::UpdateSettingsSubrows(dataActions, 0);
        reportActions.Children().Append(dataCard);
        root.Children().Append(reportActions);

        timer = mux::DispatcherTimer{};
        timer.Interval(std::chrono::seconds(15));
    }

    void Bind()
    {
        toggled = enabled.Toggled([this](const auto&, const auto&) {
            if (updating || closed || !actions.commitGeneral) return;
            const bool value = enabled.IsOn();
            enabledValue = value;
            actions.commitGeneral(generation, [value](GeneralSettings& settings) {
                settings.screenTimeEnabled = value;
            });
            ShowPaused();
        });
        cleared = clear.Click([this](const auto&, const auto&) {
            if (closed || clearDialog || !actions.clear || !root.XamlRoot()) return;
            ConfirmClear(shared_from_this(), generation);
        });
        ranged = range.SelectionChanged([this](const auto&, const auto&) {
            if (updating || closed) return;
            week = range.SelectedItem() == weekItem;
            visibleApps = kAppPageSize;
            Reload();
        });
        ticked = timer.Tick([this](const auto&, const auto&) {
            if (active && !closed) Reload();
        });
        dayChanged = dayPicker.DateChanged([this](
            const muxc::CalendarDatePicker&,
            const muxc::CalendarDatePickerDateChangedEventArgs& args) {
            if (updating || closed || week) return;
            if (const auto selected = args.NewDate())
            {
                auto date = DateKey(selected.Value());
                if (date == selectedDate) return;
                selectedDate = std::move(date);
                visibleApps = kAppPageSize;
            }
            Reload();
        });
        moreClicked = moreApps.Click([this](const auto&, const auto&) {
            if (closed) return;
            visibleApps += kAppPageSize;
            Reload();
        });
        iconThemeChanged = root.ActualThemeChanged([this](const auto&, const auto&) {
            if (closed) return;
            for (const auto& [identity, slot] : appIconSlots)
            {
                const auto cached = appImages.find(identity);
                if (cached != appImages.end() && cached->second.alternate)
                    ShowAppIcon(slot, cached->second);
            }
        });
        handlersBound = true;
    }

    static winrt::fire_and_forget ConfirmClear(std::shared_ptr<Impl> self,
        std::uint64_t requestedGeneration)
    {
        try
        {
            muxc::ContentDialog dialog;
            dialog.XamlRoot(self->root.XamlRoot());
            dialog.RequestedTheme(self->root.ActualTheme());
            dialog.Title(winrt::box_value(self->L("settings.screenTime.clear")));
            dialog.Content(winrt::box_value(self->L("settings.screenTime.clearConfirm")));
            dialog.PrimaryButtonText(self->L("settings.screenTime.clearAction"));
            dialog.CloseButtonText(self->L("settings.dialog.cancel"));
            dialog.DefaultButton(muxc::ContentDialogButton::Close);
            self->clearDialog = dialog;
            const auto result = co_await dialog.ShowAsync();
            self->clearDialog = nullptr;
            if (result == muxc::ContentDialogResult::Primary && !self->closed &&
                self->active && self->generation == requestedGeneration &&
                self->actions.clear && self->actions.clear(requestedGeneration))
            {
                self->visibleApps = kAppPageSize;
                self->Reload();
            }
        }
        catch (const winrt::hresult_error&)
        {
            self->clearDialog = nullptr;
        }
    }

    void Unbind()
    {
        if (!handlersBound) return;
        handlersBound = false;
        if (enabled) enabled.Toggled(toggled);
        if (clear) clear.Click(cleared);
        if (range) range.SelectionChanged(ranged);
        if (timer) timer.Tick(ticked);
        if (dayPicker) dayPicker.DateChanged(dayChanged);
        if (moreApps) moreApps.Click(moreClicked);
        if (root) root.ActualThemeChanged(iconThemeChanged);
    }

    void ShowPaused()
    {
        paused.Text(L("settings.screenTime.paused"));
        paused.Visibility(enabledValue
            ? mux::Visibility::Collapsed : mux::Visibility::Visible);
    }

    void Reload()
    {
        constexpr int weekDays = 7;
        const auto history = snowdesktop::screen_time::LoadReports(
            GetDataFilePath(L"SnowDesktop.screen-time.json"));
        const auto today = calendar::CalendarService::CurrentLocalNow().date;
        const screen_time::DayReport emptyDay;
        const auto reportForDate = [&](const std::string& date) -> const screen_time::DayReport& {
            const auto found = std::find_if(history.begin(), history.end(),
                [&](const auto& item) { return item.date == date; });
            return found != history.end() ? *found : emptyDay;
        };

        dayPicker.Visibility(week ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        weekCaption.Visibility(week ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (week)
        {
            std::int64_t sum = 0;
            std::map<std::string, screen_time::AppTotal> apps;
            std::vector<std::int64_t> totals;
            std::vector<std::wstring> dates;
            totals.reserve(weekDays);
            dates.reserve(weekDays);
            for (int offset = 1 - weekDays; offset <= 0; ++offset)
            {
                const auto date = *calendar::CalendarService::AddDays(today, offset);
                const auto& day = reportForDate(date);
                sum += day.totalSeconds;
                totals.push_back(day.totalSeconds);
                dates.push_back(Widen(date));
                for (const auto& app : day.apps)
                {
                    auto& totalForApp = apps[app.identity];
                    totalForApp.name = app.name;
                    totalForApp.identity = app.identity;
                    totalForApp.seconds += app.seconds;
                }
            }
            total.Text(Duration(localize, sum));
            chartHost.Child(UsageChart(totals, dates, localize, accentStyle, dividerStyle));
            std::vector<snowdesktop::screen_time::AppTotal> ranked;
            ranked.reserve(apps.size());
            for (auto& entry : apps)
                ranked.push_back(std::move(entry.second));
            std::sort(ranked.begin(), ranked.end(),
                [](const auto& left, const auto& right) {
                    return left.seconds > right.seconds;
                });
            AppendApps(ranked);
            return;
        }

        auto firstDate = *calendar::CalendarService::AddDays(today, 1 - weekDays);
        auto minimum = *PickerDate(firstDate);
        for (const auto& day : history)
        {
            if (day.date >= firstDate) break;
            if (const auto candidate = PickerDate(day.date))
            {
                firstDate = day.date;
                minimum = *candidate;
                break;
            }
        }
        if (selectedDate < firstDate || selectedDate > today)
            selectedDate = today;

        updating = true;
        const auto maximum = *PickerDate(today);
        if (maximum > dayPicker.MaxDate()) dayPicker.MaxDate(maximum);
        if (minimum != dayPicker.MinDate()) dayPicker.MinDate(minimum);
        if (maximum != dayPicker.MaxDate()) dayPicker.MaxDate(maximum);
        const auto current = dayPicker.Date();
        if (!current || DateKey(current.Value()) != selectedDate)
        {
            const auto selected = *PickerDate(selectedDate);
            dayPicker.Date(winrt::box_value(selected).as<wf::IReference<wf::DateTime>>());
        }
        updating = false;
        const auto& day = reportForDate(selectedDate);
        total.Text(Duration(localize, day.totalSeconds));
        chartHost.Child(UsageChart(
            std::vector<std::int64_t>(day.hours.begin(), day.hours.end()),
            {}, localize, accentStyle, dividerStyle));
        AppendApps(day.apps);
    }

    void AppendApps(const std::vector<snowdesktop::screen_time::AppTotal>& apps)
    {
        appIconSlots.clear();
        moreApps.Visibility(apps.size() > visibleApps
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (apps.empty())
        {
            auto empty = SmallLabel(L(week ? "settings.screenTime.emptyWeek" :
                "settings.screenTime.empty"));
            empty.TextWrapping(mux::TextWrapping::Wrap);
            appsHost.Child(empty);
            return;
        }
        const auto peak = std::max<std::int64_t>(1, apps.front().seconds);
        const auto limit = std::min(apps.size(), visibleApps);
        muxc::Grid rows;
        std::vector<std::string> missingIcons;
        rows.ColumnSpacing(12);
        AddColumn(rows, 3);
        AddColumn(rows, 1);
        AddColumn(rows, 0);
        for (std::size_t index = 0; index < limit; ++index)
        {
            const auto& app = apps[index];
            const auto rowIndex = static_cast<int>(index);
            muxc::RowDefinition row;
            row.Height(mux::GridLengthHelper::Auto());
            row.MinHeight(32);
            rows.RowDefinitions().Append(row);
            if (index > 0)
            {
                muxc::Border divider;
                divider.Style(dividerStyle);
                divider.Height(1);
                divider.VerticalAlignment(mux::VerticalAlignment::Top);
                muxc::Grid::SetColumnSpan(divider, 3);
                muxc::Grid::SetRow(divider, rowIndex);
                rows.Children().Append(divider);
            }
            muxc::TextBlock name;
            name.Text(Widen(app.name));
            name.TextTrimming(mux::TextTrimming::CharacterEllipsis);
            name.VerticalAlignment(mux::VerticalAlignment::Center);
            muxc::ToolTipService::SetToolTip(name, winrt::box_value(name.Text()));
            muxc::Grid appName;
            appName.ColumnSpacing(8);
            AddColumn(appName, 0);
            AddColumn(appName, 1);
            muxc::Border icon;
            icon.Width(20);
            icon.Height(20);
            icon.VerticalAlignment(mux::VerticalAlignment::Center);
            if (!app.identity.empty()) appIconSlots.emplace(app.identity, icon);
            if (const auto cached = appImages.find(app.identity); cached != appImages.end())
                ShowAppIcon(icon, cached->second);
            else
            {
                muxc::SymbolIcon fallback{muxc::Symbol::AllApps};
                fallback.Opacity(0.7);
                icon.Child(fallback);
                if (!app.identity.empty())
                    missingIcons.push_back(app.identity);
            }
            appName.Children().Append(icon);
            muxc::Grid::SetColumn(name, 1);
            appName.Children().Append(name);
            const auto bar = UsageTrack(app.seconds, peak, accentStyle, dividerStyle);
            auto amount = SmallLabel(Duration(localize, app.seconds));
            amount.VerticalAlignment(mux::VerticalAlignment::Center);
            amount.HorizontalAlignment(mux::HorizontalAlignment::Right);
            muxc::Grid::SetRow(appName, rowIndex);
            muxc::Grid::SetRow(bar, rowIndex);
            muxc::Grid::SetRow(amount, rowIndex);
            muxc::Grid::SetColumn(bar, 1);
            muxc::Grid::SetColumn(amount, 2);
            rows.Children().Append(appName);
            rows.Children().Append(bar);
            rows.Children().Append(amount);
        }
        appsHost.Child(rows);
        if (!missingIcons.empty())
            ResolveIcons(root.DispatcherQueue(), weak_from_this(), std::move(missingIcons));
    }

    void ShowAppIcon(const muxc::Border& slot, const AppIconImages& images) const
    {
        const auto source = images.alternate && root.ActualTheme() == images.alternateTheme
            ? images.alternate : images.original;
        if (const auto image = slot.Child().try_as<muxc::Image>())
        {
            image.Source(source);
            return;
        }
        muxc::Image image;
        image.Source(source);
        slot.Child(image);
    }

    void ApplyAppIcon(const std::string& identity, const screen_time::AppIcon& pixels)
    {
        if (closed) return;
        auto existing = appImages.find(identity);
        if (existing == appImages.end())
        {
            AppIconImages images;
            images.original = AppIconBitmap(pixels);
            if (!images.original) return;
            images.alternateTheme = LowContrastTheme(pixels);
            if (images.alternateTheme != mux::ElementTheme::Default)
                images.alternate = AppIconBitmap(pixels,
                    images.alternateTheme == mux::ElementTheme::Light ? 40 : 232);
            if (appImages.size() >= 128) appImages.erase(appImages.begin());
            existing = appImages.emplace(identity, std::move(images)).first;
        }
        // The report may have replaced its rows while the lookup was running.
        // Only update the slot for this application in the current report.
        if (const auto slot = appIconSlots.find(identity); slot != appIconSlots.end())
            ShowAppIcon(slot->second, existing->second);
    }

    static winrt::fire_and_forget ResolveIcons(
        winrt::Microsoft::UI::Dispatching::DispatcherQueue queue, std::weak_ptr<Impl> owner,
        std::vector<std::string> identities)
    {
        if (!queue) co_return;
        try
        {
            co_await winrt::resume_background();
            const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) co_return;
            struct Apartment
            {
                HRESULT result;
                ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
            } apartment{initialized};
            for (auto& identity : identities)
            {
                if (owner.expired()) co_return;
                const auto pixels = screen_time::LoadAppIcon(identity);
                if (!pixels) continue;
                if (!queue.TryEnqueue([owner, identity = std::move(identity), pixels] {
                    try
                    {
                        if (const auto self = owner.lock()) self->ApplyAppIcon(identity, *pixels);
                    }
                    catch (const winrt::hresult_error&) {}
                })) co_return;
            }
        }
        catch (const winrt::hresult_error&)
        {
            // The page can close before the image work returns to its dispatcher.
        }
    }
};

ScreenTimePagePresenter::ScreenTimePagePresenter(
    LocalizeCallback localize, const mux::Style& cardStyle)
    : impl_(std::make_shared<Impl>())
{
    impl_->localize = std::move(localize);
    impl_->cardStyle = cardStyle;
    impl_->Build();
    impl_->Bind();
    RefreshLocalizedText();
}

ScreenTimePagePresenter::~ScreenTimePagePresenter()
{
    if (impl_) impl_->Unbind();
}

void ScreenTimePagePresenter::SetActions(ScreenTimePageActions actions)
{
    impl_->actions = std::move(actions);
}

mux::UIElement ScreenTimePagePresenter::Content() const
{
    return impl_->root;
}

void ScreenTimePagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    SetCollectionState(snapshot.generation,
        snapshot.values.general.screenTimeEnabled);
}

void ScreenTimePagePresenter::SetCollectionState(
    std::uint64_t generation, bool enabled)
{
    impl_->generation = generation;
    impl_->enabledValue = enabled;
    impl_->updating = true;
    impl_->enabled.IsOn(impl_->enabledValue);
    impl_->updating = false;
    impl_->ShowPaused();
    impl_->Reload();
}

void ScreenTimePagePresenter::RefreshLocalizedText()
{
    impl_->trackingTitle.Text(impl_->L("settings.screenTime.trackingSection"));
    impl_->enabledRow.SetText(impl_->L("settings.screenTime.enabled"),
        impl_->L("settings.screenTime.enabledHint"));
    impl_->enabled.OnContent(winrt::box_value(impl_->L("app.interact.on")));
    impl_->enabled.OffContent(winrt::box_value(impl_->L("app.interact.off")));
    impl_->clear.Content(winrt::box_value(
        impl_->L("settings.screenTime.clearAction")));
    impl_->clearRow.SetText(impl_->L("settings.screenTime.clear"));
    impl_->moreApps.Content(winrt::box_value(impl_->L("settings.screenTime.showMoreApps")));
    impl_->dayItem.Text(impl_->L("settings.screenTime.day"));
    impl_->weekItem.Text(impl_->L("settings.screenTime.week"));
    impl_->overviewTitle.Text(impl_->L("settings.screenTime.overview"));
    impl_->appsTitle.Text(impl_->L("settings.screenTime.appUsage"));
    impl_->weekCaption.Text(impl_->L("settings.screenTime.recentWeek"));
    muxa::AutomationProperties::SetName(impl_->dayPicker,
        impl_->L("settings.screenTime.day"));
    impl_->ShowPaused();
    if (impl_->active) impl_->Reload();
}

void ScreenTimePagePresenter::RegisterFocusTargets(
    const FocusRegistrar& registrar) const
{
    if (!registrar) return;
    registrar("screenTime.enabled", impl_->enabled);
    registrar("screenTime.clear", impl_->clear);
    registrar("screenTime.report", impl_->range);
}

void ScreenTimePagePresenter::Activate()
{
    impl_->active = true;
    if (!impl_->range.SelectedItem())
    {
        impl_->updating = true;
        impl_->range.SelectedItem(impl_->dayItem);
        impl_->updating = false;
    }
    impl_->Reload();
    impl_->timer.Start();
}

void ScreenTimePagePresenter::Deactivate()
{
    impl_->active = false;
    if (impl_->timer) impl_->timer.Stop();
    if (impl_->dayPicker.IsCalendarOpen()) impl_->dayPicker.IsCalendarOpen(false);
    if (impl_->clearDialog) impl_->clearDialog.Hide();
}

void ScreenTimePagePresenter::Close()
{
    impl_->closed = true;
    Deactivate();
    impl_->Unbind();
}

} // namespace snowdesktop::winui
