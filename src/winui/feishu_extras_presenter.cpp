#include "pch.h"
#include "feishu_extras_presenter.h"

#include "common/utils.h"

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
}

struct FeishuExtrasPresenter::Impl : std::enable_shared_from_this<Impl>
{
    Localizer localize;
    Submit submit;
    calendar::FeishuSnapshot state;
    muxc::StackPanel root, taskPanel, attendeePanel, taskToolbar, attendeeToolbar, buttons;
    muxc::Expander taskSection, attendeeSection;
    muxc::ComboBox taskLists, events, replies;
    muxc::ListView tasks, attendees;
    muxc::TextBox inviteEmail;
    muxc::Button loadTasks, addTask, editTask, removeTask, completeTask, subtasks, parent,
        loadAttendees, invite, removeAttendee, reply;
    muxc::ContentDialog dialog{nullptr};
    bool updating = false;

    Impl(Localizer labels, Submit action) : localize(std::move(labels)), submit(std::move(action))
    {
        root.Spacing(8);
        taskPanel.Spacing(8);
        attendeePanel.Spacing(8);
        taskToolbar.Spacing(8);
        buttons.Spacing(8);
        attendeeToolbar.Spacing(8);
        taskSection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        attendeeSection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        taskSection.Content(taskPanel);
        attendeeSection.Content(attendeePanel);
        root.Children().Append(taskSection);
        root.Children().Append(attendeeSection);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{
            taskLists, taskToolbar, tasks, buttons}) taskPanel.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 3>{
            loadTasks, addTask, parent}) taskToolbar.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 4>{
            editTask, completeTask, subtasks, removeTask}) buttons.Children().Append(item);
        for (const mux::UIElement& item : std::array<mux::UIElement, 7>{
            events, loadAttendees, attendees, inviteEmail, attendeeToolbar, replies, reply})
            attendeePanel.Children().Append(item);
        attendeeToolbar.Children().Append(invite);
        attendeeToolbar.Children().Append(removeAttendee);
        tasks.MaxHeight(260);
        attendees.MaxHeight(180);
        inviteEmail.MaxLength(320);
        auto click = [](const muxc::Button& button, auto action) {
            button.Click([action](const auto&, const auto&) { action(); });
        };
        click(loadTasks, [this] { Send(TaskRequest(FeishuExtraAction::TaskLists)); });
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
        events.SelectionChanged([this](const auto&, const auto&) { UpdateButtons(); });
        Localize();
    }

    std::wstring L(std::string_view key) const { return localize(key); }
    bool Send(FeishuExtraCommand command) { return submit(std::move(command)); }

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
        taskSection.Visibility(state.extra.tasksEnabled ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        attendeeSection.Visibility(state.connected ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        taskLists.IsEnabled(ready);
        loadTasks.IsEnabled(ready);
        addTask.IsEnabled(ready);
        parent.IsEnabled(ready && !state.extra.parentTask.empty());
        editTask.IsEnabled(ready && task);
        completeTask.IsEnabled(ready && task);
        completeTask.Content(winrt::box_value(L(task && task->completed ?
            "settings.calendar.feishuReopenTask" : "settings.calendar.feishuCompleteTask")));
        subtasks.IsEnabled(ready && task);
        removeTask.IsEnabled(ready && task);
        loadAttendees.IsEnabled(ready && event);
        attendees.Visibility(loaded ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        invite.IsEnabled(ready && event && event->writable);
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
        const bool attendeesChanged = current.extra.attendees != state.extra.attendees;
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
        events.Header(winrt::box_value(L("settings.calendar.events")));
        taskLists.Header(winrt::box_value(L("settings.calendar.feishuTaskLists")));
        inviteEmail.Header(winrt::box_value(L("settings.calendar.feishuAttendeeEmail")));
        const auto button = [&](const muxc::Button& target, const char* key) { target.Content(winrt::box_value(L(key))); };
        button(loadTasks, "settings.calendar.refresh");
        button(loadAttendees, "settings.calendar.refresh");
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
