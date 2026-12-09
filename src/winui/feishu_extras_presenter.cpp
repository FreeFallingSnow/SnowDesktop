#include "pch.h"
#include "feishu_extras_presenter.h"

#include "common/utils.h"
#include "settings_presenter_controls.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using calendar::FeishuExtraAction;
using calendar::FeishuExtraCommand;

namespace
{
std::wstring DueDate(const std::string& text)
{
    using namespace std::chrono;
    std::int64_t ticks = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, ticks);
    if (parsed.ec != std::errc{} || parsed.ptr != end || ticks <= 0 || ticks > 253402214399000LL) return {};
    const auto day = floor<days>(current_zone()->to_local(sys_time<milliseconds>{milliseconds{ticks}}));
    return std::format(L"{:%F}", year_month_day{sys_days{day.time_since_epoch()}});
}

mux::Visibility Visible(bool value)
{
    return value ? mux::Visibility::Visible : mux::Visibility::Collapsed;
}

muxc::Grid Toolbar(const mux::FrameworkElement& field, const mux::FrameworkElement& actions)
{
    muxc::Grid row;
    row.ColumnSpacing(8);
    muxc::ColumnDefinition flexible, compact;
    flexible.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
    compact.Width(mux::GridLengthHelper::Auto());
    row.ColumnDefinitions().Append(flexible);
    row.ColumnDefinitions().Append(compact);
    field.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    actions.VerticalAlignment(mux::VerticalAlignment::Bottom);
    muxc::Grid::SetColumn(actions, 1);
    row.Children().Append(field);
    row.Children().Append(actions);
    return row;
}
}

struct FeishuExtrasPresenter::Impl : std::enable_shared_from_this<Impl>
{
    Localizer localize;
    Submit submit;
    calendar::FeishuSnapshot state;
    muxc::StackPanel root, taskPanel, attendeePanel, taskToolbar, attendeeActions, taskActions;
    muxc::Expander taskSection, attendeeSection;
    muxc::ComboBox taskLists, events, replies;
    muxc::ListView tasks, attendees;
    muxc::TextBox inviteEmail;
    muxc::TextBlock taskEmpty, eventEmpty, attendeeEmpty;
    muxc::Grid inviteRow{nullptr}, replyRow{nullptr};
    muxc::Button loadTasks, addTask, editTask, removeTask, completeTask, subtasks, parent,
        loadAttendees, invite, removeAttendee, reply;
    muxc::ContentDialog dialog{nullptr};
    bool updating = false;
    bool tasksRequested = false;

    Impl(Localizer labels, Submit action) : localize(std::move(labels)), submit(std::move(action))
    {
        root.Spacing(8);
        taskPanel.Spacing(8);
        attendeePanel.Spacing(8);
        taskToolbar.Spacing(8);
        taskToolbar.Orientation(muxc::Orientation::Horizontal);
        taskActions.Spacing(8);
        attendeeActions.Spacing(8);
        attendeeActions.Orientation(muxc::Orientation::Horizontal);
        taskSection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        attendeeSection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        taskSection.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        attendeeSection.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        taskSection.IsExpanded(false);
        attendeeSection.IsExpanded(false);
        taskSection.Content(taskPanel);
        attendeeSection.Content(attendeePanel);
        root.Children().Append(taskSection);
        root.Children().Append(attendeeSection);
        for (const auto& placeholder : {taskEmpty, eventEmpty, attendeeEmpty})
            placeholder.TextWrapping(mux::TextWrapping::Wrap);
        taskPanel.Children().Append(Toolbar(taskLists, taskToolbar));
        taskPanel.Children().Append(taskEmpty);
        taskPanel.Children().Append(tasks);
        taskPanel.Children().Append(taskActions);
        for (const mux::UIElement& item : std::array<mux::UIElement, 3>{
            loadTasks, addTask, parent}) taskToolbar.Children().Append(item);
        taskActions.Children().Append(Toolbar(editTask, completeTask));
        taskActions.Children().Append(Toolbar(subtasks, removeTask));
        inviteRow = Toolbar(inviteEmail, invite);
        replyRow = Toolbar(replies, reply);
        attendeeActions.Children().Append(removeAttendee);
        for (const mux::UIElement& item : std::array<mux::UIElement, 7>{
            Toolbar(events, loadAttendees), eventEmpty, attendeeEmpty, attendees, attendeeActions, inviteRow, replyRow})
            attendeePanel.Children().Append(item);
        tasks.MaxHeight(260);
        attendees.MaxHeight(180);
        inviteEmail.MaxLength(320);
        auto click = [](const muxc::Button& button, auto action) {
            button.Click([action](const auto&, const auto&) { action(); });
        };
        click(loadTasks, [this] { LoadTasks(); });
        click(addTask, [this] { EditTask(true); });
        click(editTask, [this] { EditTask(false); });
        click(removeTask, [this] {
            if (const auto* item = SelectedTask())
            {
                auto request = TaskRequest(FeishuExtraAction::TaskRemove);
                request.id = item->id;
                Confirm(std::move(request), Utf8ToWide(item->title));
            }
        });
        click(completeTask, [this] {
            if (const auto* item = SelectedTask())
            {
                auto request = TaskRequest(FeishuExtraAction::TaskComplete);
                request.id = item->id;
                request.completed = !item->completed;
                Send(std::move(request));
            }
        });
        click(subtasks, [this] {
            if (const auto* item = SelectedTask())
            {
                auto request = TaskRequest(FeishuExtraAction::Subtasks);
                request.parentTask = item->id;
                Send(std::move(request));
            }
        });
        click(parent, [this] {
            auto request = TaskRequest(FeishuExtraAction::Tasks);
            request.parentTask.clear();
            Send(std::move(request));
        });
        click(loadAttendees, [this] { Send(EventRequest(FeishuExtraAction::Attendees)); });
        click(invite, [this] {
            auto request = EventRequest(FeishuExtraAction::Invite);
            request.value = WideToUtf8(std::wstring(inviteEmail.Text()));
            if (Send(std::move(request))) inviteEmail.Text(L"");
        });
        click(removeAttendee, [this] {
            const auto index = attendees.SelectedIndex();
            if (index < 0 || static_cast<std::size_t>(index) >= state.extra.attendees.size()) return;
            auto request = EventRequest(FeishuExtraAction::RemoveAttendee);
            const auto& person = state.extra.attendees[static_cast<std::size_t>(index)];
            request.value = person.id;
            Confirm(std::move(request), Utf8ToWide(person.name));
        });
        click(reply, [this] {
            constexpr std::array responses{"accept", "tentative", "decline"};
            const auto index = replies.SelectedIndex();
            if (index < 0 || static_cast<std::size_t>(index) >= responses.size()) return;
            auto request = EventRequest(FeishuExtraAction::Reply);
            request.value = responses[static_cast<std::size_t>(index)];
            Send(std::move(request));
        });
        taskLists.SelectionChanged([this](const auto&, const auto&) {
            if (updating) return;
            const auto index = taskLists.SelectedIndex();
            if (index < 0 || static_cast<std::size_t>(index) > state.extra.lists.size()) return;
            FeishuExtraCommand request;
            request.action = FeishuExtraAction::Tasks;
            if (index > 0) request.taskList = state.extra.lists[static_cast<std::size_t>(index - 1)].id;
            Send(std::move(request));
        });
        tasks.SelectionChanged([this](const auto&, const auto&) { UpdateButtons(); });
        attendees.SelectionChanged([this](const auto&, const auto&) { UpdateButtons(); });
        events.SelectionChanged([this](const auto&, const auto&) {
            UpdateButtons();
            if (!updating && !state.busy && SelectedEvent())
                Send(EventRequest(FeishuExtraAction::Attendees));
        });
        inviteEmail.TextChanged([this](const auto&, const auto&) { UpdateButtons(); });
        taskSection.Expanding([this](const auto&, const auto&) {
            if (state.connected && state.extra.tasksEnabled && !state.busy && !tasksRequested) LoadTasks();
        });
        Localize();
    }

    std::wstring L(std::string_view key) const { return localize(key); }
    bool Send(FeishuExtraCommand command) { return submit(std::move(command)); }

    void LoadTasks()
    {
        tasksRequested = true;
        if (!Send(TaskRequest(FeishuExtraAction::TaskLists))) tasksRequested = false;
        UpdateButtons();
    }

    const calendar::FeishuTaskItem* SelectedTask() const
    {
        const auto index = tasks.SelectedIndex();
        return index >= 0 && static_cast<std::size_t>(index) < state.extra.tasks.size()
            ? &state.extra.tasks[static_cast<std::size_t>(index)] : nullptr;
    }

    const calendar::FeishuEvent* SelectedEvent() const
    {
        const auto index = events.SelectedIndex();
        return index >= 0 && static_cast<std::size_t>(index) < state.events.size()
            ? &state.events[static_cast<std::size_t>(index)] : nullptr;
    }

    FeishuExtraCommand TaskRequest(FeishuExtraAction action) const
    {
        FeishuExtraCommand request;
        request.action = action;
        request.parentTask = state.extra.parentTask;
        request.taskList = state.extra.taskList;
        return request;
    }

    FeishuExtraCommand EventRequest(FeishuExtraAction action) const
    {
        FeishuExtraCommand request;
        request.action = action;
        if (const auto* event = SelectedEvent())
        {
            request.id = event->id;
            request.calendarId = event->calendarId;
        }
        return request;
    }

    winrt::fire_and_forget EditTask(bool create)
    {
        const auto keepAlive = shared_from_this();
        const auto* item = SelectedTask();
        if (dialog || (!create && !item)) co_return;
        auto request = TaskRequest(create ? FeishuExtraAction::TaskCreate : FeishuExtraAction::TaskUpdate);
        muxc::TextBox title, notes;
        muxc::StackPanel form;
        form.Spacing(8);
        title.Header(winrt::box_value(L("settings.calendar.title")));
        title.MaxLength(512);
        notes.Header(winrt::box_value(L("settings.calendar.notes")));
        notes.AcceptsReturn(true);
        notes.MaxLength(8192);
        if (!create)
        {
            request.id = item->id;
            title.Text(Utf8ToWide(item->title));
            notes.Text(Utf8ToWide(item->notes));
        }
        form.Children().Append(title);
        form.Children().Append(notes);
        try
        {
            muxc::ContentDialog editor;
            dialog = editor;
            editor.XamlRoot(root.XamlRoot());
            editor.Title(winrt::box_value(L(create ? "settings.calendar.feishuAddTask" : "settings.calendar.feishuEditTask")));
            editor.Content(form);
            editor.PrimaryButtonText(L("app.settings.apply"));
            editor.CloseButtonText(L("app.settings.cancel"));
            editor.DefaultButton(muxc::ContentDialogButton::Primary);
            const auto result = co_await editor.ShowAsync();
            dialog = nullptr;
            if (result != muxc::ContentDialogResult::Primary || !submit) co_return;
            request.title = WideToUtf8(std::wstring(title.Text()));
            request.notes = WideToUtf8(std::wstring(notes.Text()));
            Send(std::move(request));
        }
        catch (...) { dialog = nullptr; }
    }

    winrt::fire_and_forget Confirm(FeishuExtraCommand command, std::wstring name)
    {
        const auto keepAlive = shared_from_this();
        if (dialog) co_return;
        try
        {
            muxc::ContentDialog editor;
            dialog = editor;
            editor.XamlRoot(root.XamlRoot());
            editor.Title(winrt::box_value(L("app.settings.delete")));
            editor.Content(winrt::box_value(name));
            editor.PrimaryButtonText(L("app.settings.delete"));
            editor.CloseButtonText(L("app.settings.cancel"));
            editor.DefaultButton(muxc::ContentDialogButton::Close);
            const auto result = co_await editor.ShowAsync();
            dialog = nullptr;
            if (result == muxc::ContentDialogResult::Primary && submit) Send(std::move(command));
        }
        catch (...) { dialog = nullptr; }
    }

    void UpdateButtons()
    {
        const auto* task = SelectedTask();
        const auto* event = SelectedEvent();
        const bool loaded = event && state.extra.calendarId == event->calendarId && state.extra.eventId == event->id;
        const bool ready = state.connected && !state.busy;
        const bool inSubtasks = !state.extra.parentTask.empty();
        taskSection.Visibility(Visible(state.connected && state.extra.tasksEnabled));
        attendeeSection.Visibility(Visible(state.connected));
        tasks.Visibility(Visible(!state.extra.tasks.empty()));
        taskEmpty.Visibility(Visible(state.extra.tasks.empty()));
        taskEmpty.Text(L(state.busy ? "settings.calendar.subscriptionPending" :
            tasksRequested ? "settings.calendar.feishuTasksEmpty" : "settings.calendar.feishuTasksLoad"));
        taskActions.Visibility(Visible(task != nullptr));
        taskLists.IsEnabled(ready);
        loadTasks.IsEnabled(ready);
        addTask.IsEnabled(ready);
        parent.Visibility(Visible(inSubtasks));
        parent.IsEnabled(ready && inSubtasks);
        editTask.IsEnabled(ready && task);
        completeTask.IsEnabled(ready && task);
        completeTask.Content(winrt::box_value(L(task && task->completed ?
            "settings.calendar.feishuReopenTask" : "settings.calendar.feishuCompleteTask")));
        subtasks.IsEnabled(ready && task);
        removeTask.IsEnabled(ready && task);
        events.IsEnabled(ready && !state.events.empty());
        eventEmpty.Visibility(Visible(state.events.empty()));
        loadAttendees.Visibility(Visible(event != nullptr));
        loadAttendees.IsEnabled(ready && event);
        attendeeEmpty.Visibility(Visible(loaded && state.extra.attendees.empty()));
        attendees.Visibility(Visible(loaded && !state.extra.attendees.empty()));
        attendeeActions.Visibility(Visible(loaded && attendees.SelectedIndex() >= 0 && event->writable));
        inviteRow.Visibility(Visible(event && event->writable));
        replyRow.Visibility(Visible(event != nullptr));
        invite.IsEnabled(ready && event && event->writable && !inviteEmail.Text().empty());
        removeAttendee.IsEnabled(ready && loaded && attendees.SelectedIndex() >= 0 && event->writable);
        reply.IsEnabled(ready && event);
    }

    void Update(const calendar::FeishuSnapshot& current)
    {
        const auto selectedTask = SelectedTask() ? SelectedTask()->id : std::string{};
        const auto selectedEvent = SelectedEvent() ? SelectedEvent()->id : std::string{};
        const auto selectedCalendar = SelectedEvent() ? SelectedEvent()->calendarId : std::string{};
        const bool tasksChanged = current.extra.tasks != state.extra.tasks;
        const bool listsChanged = current.extra.lists != state.extra.lists || current.extra.taskList != state.extra.taskList;
        const bool eventsChanged = current.events != state.events;
        const bool attendeesChanged = current.extra.attendees != state.extra.attendees ||
            current.extra.calendarId != state.extra.calendarId || current.extra.eventId != state.extra.eventId;
        if (!current.connected || (state.deviceStep != calendar::FeishuDeviceStep::None && !current.busy &&
            current.result == calendar::FeishuResult::Ready))
        {
            tasksRequested = false;
            taskSection.IsExpanded(false);
            attendeeSection.IsExpanded(false);
        }
        updating = true;
        state = current;
        if (listsChanged || taskLists.Items().Size() == 0)
        {
            taskLists.Items().Clear();
            taskLists.Items().Append(winrt::box_value(L("settings.calendar.feishuMyTasks")));
            int selected = 0;
            for (const auto& row : state.extra.lists)
            {
                taskLists.Items().Append(winrt::box_value(Utf8ToWide(row.name)));
                if (row.id == state.extra.taskList) selected = static_cast<int>(taskLists.Items().Size()) - 1;
            }
            taskLists.SelectedIndex(selected);
        }
        if (tasksChanged)
        {
            tasks.Items().Clear();
            int selected = -1;
            for (const auto& row : state.extra.tasks)
            {
                const auto due = DueDate(row.due);
                tasks.Items().Append(winrt::box_value(std::wstring(row.completed ? L"\u2713 " : L"") +
                    Utf8ToWide(row.title) + (due.empty() ? L"" : L"  ·  " + due)));
                if (row.id == selectedTask) selected = static_cast<int>(tasks.Items().Size()) - 1;
            }
            tasks.SelectedIndex(selected);
        }
        if (eventsChanged)
        {
            events.Items().Clear();
            int selected = -1;
            for (const auto& row : state.events)
            {
                const auto source = std::ranges::find(state.calendars, row.calendarId, &calendar::FeishuCalendarInfo::id);
                events.Items().Append(winrt::box_value(Utf8ToWide(row.startDate + "  " + row.title +
                    (source != state.calendars.end() ? "  ·  " + source->name : ""))));
                if (row.id == selectedEvent && row.calendarId == selectedCalendar)
                    selected = static_cast<int>(events.Items().Size()) - 1;
            }
            events.SelectedIndex(selected);
        }
        if (attendeesChanged)
        {
            attendees.Items().Clear();
            for (const auto& row : state.extra.attendees)
            {
                const std::wstring response = row.status == "accept" ? L("settings.calendar.feishuAccept") :
                    row.status == "tentative" ? L("settings.calendar.feishuTentative") :
                    row.status == "decline" ? L("settings.calendar.feishuDecline") : L"";
                attendees.Items().Append(winrt::box_value(Utf8ToWide(row.name) +
                    (response.empty() ? L"" : L"  ·  " + response)));
            }
        }
        updating = false;
        UpdateButtons();
    }

    void Localize()
    {
        taskSection.Header(winrt::box_value(L("settings.calendar.feishuTasks")));
        attendeeSection.Header(winrt::box_value(L("settings.calendar.feishuAttendees")));
        events.Header(winrt::box_value(L("settings.calendar.feishuRemoteEvents")));
        eventEmpty.Text(L("settings.calendar.feishuRemoteEventsEmpty"));
        attendeeEmpty.Text(L("settings.calendar.feishuAttendeesEmpty"));
        taskLists.Header(winrt::box_value(L("settings.calendar.feishuTaskLists")));
        inviteEmail.Header(winrt::box_value(L("settings.calendar.feishuAttendeeEmail")));
        const auto button = [&](const muxc::Button& target, const char* key) { target.Content(winrt::box_value(L(key))); };
        button(loadTasks, "settings.calendar.feishuRefreshTasks");
        button(loadAttendees, "settings.calendar.feishuRefreshAttendees");
        button(addTask, "settings.calendar.feishuAddTask");
        button(editTask, "settings.calendar.feishuEditTask");
        button(parent, "settings.shell.back");
        button(subtasks, "settings.calendar.feishuSubtasks");
        button(removeTask, "app.settings.delete");
        button(invite, "settings.calendar.feishuInvite");
        button(removeAttendee, "app.settings.delete");
        button(reply, "settings.calendar.feishuReply");
        replies.Items().Clear();
        for (const auto* key : {"settings.calendar.feishuAccept","settings.calendar.feishuTentative","settings.calendar.feishuDecline"})
            replies.Items().Append(winrt::box_value(L(key)));
        replies.SelectedIndex(0);
        UpdateButtons();
    }
};

FeishuExtrasPresenter::FeishuExtrasPresenter(Localizer localize, Submit submit)
    : impl_(std::make_shared<Impl>(std::move(localize), std::move(submit))) {}
FeishuExtrasPresenter::~FeishuExtrasPresenter()
{
    impl_->submit = {};
    if (impl_->dialog) impl_->dialog.Hide();
}
mux::FrameworkElement FeishuExtrasPresenter::Content() const { return impl_->root; }
void FeishuExtrasPresenter::Localize() { impl_->Localize(); }
void FeishuExtrasPresenter::Update(const calendar::FeishuSnapshot& state) { impl_->Update(state); }
}
