#include "ui/render/choice_dialog.h"
#include "operation_feedback.h"
#include "operation_recovery_dialog.h"
#include <commctrl.h>
#include <shobjidl.h>
#include "diagnostics/diagnostic_log.h"
#include "common/l10n.h"
#include "launcher_messages.h"
#include "common/language_fallback.h"
#include "ui/render/ui_animation_scheduler.h"
#include <deque>
#include <iterator>
#include <vector>

namespace snowdesktop::operation_feedback
{
namespace
{
constexpr UINT kDeliver = WM_APP + 1;
constexpr UINT_PTR kNotificationRetryTimer = 1;
constexpr UINT kNotificationRetryMs = 2000;
struct DialogPresentation
{
    UiAnimationScheduler* animations = nullptr;
    std::function<void()> flush;
    DialogPresentation* previous = nullptr;
    std::function<void(std::wstring, std::wstring)> queueNotification;
};
thread_local DialogPresentation* dialogPresentation = nullptr;

std::unique_ptr<UiAnimationScheduler::MessagePumpScope> BeginDialogPresentation()
{
    if (!dialogPresentation || !dialogPresentation->animations ||
        !dialogPresentation->animations->WaitHandle()) return {};
    auto pump = std::make_unique<UiAnimationScheduler::MessagePumpScope>(
        *dialogPresentation->animations, dialogPresentation->flush);
    if (!pump->IsAvailable())
        WriteDiagnosticLogEntry(L"Operation dialog animation pump unavailable",
            DiagnosticLogLevel::Warning);
    return pump;
}

// Win32 promotes a child owner to its top-level ancestor. Only let a
// process-local top-level window participate in disabling and re-enabling.
HWND ModalOwner(HWND owner)
{
    DWORD process = 0;
    if (!owner || !GetWindowThreadProcessId(owner, &process) || process != GetCurrentProcessId() ||
        GetAncestor(owner, GA_ROOT) != owner || GetParent(owner) == HWND_MESSAGE ||
        (GetWindowLongPtrW(owner, GWL_STYLE) & WS_CHILD)) return nullptr;
    return owner;
}

std::wstring Describe(const Failure& failure)
{
    std::wstring message = Locale::Instance().TrW(failure.messageKey.c_str());
    if (failure.messageKey == "app.operation.startFailed" && message == L"app.operation.startFailed")
    {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
        char name[LOCALE_NAME_MAX_LENGTH * 4]{};
        WideCharToMultiByte(CP_UTF8, 0, locale, -1, name, sizeof(name), nullptr, nullptr);
        std::vector<std::string> languages;
        for (const auto& entry : kLauncherMessages) languages.emplace_back(entry.language);
        auto selected = localization::ResolveBestLanguage(languages, name);
        if (selected.empty()) selected = "en-US";
        for (const auto& entry : kLauncherMessages)
            if (selected == entry.language) message = entry.startup;
    }
    if (!failure.detail.empty()) message += L"\n\n" + failure.detail;
    if (failure.error)
    {
        wchar_t text[1024]{};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, failure.error, 0, text, static_cast<DWORD>(std::size(text)), nullptr);
        message += L"\n\n" + _LFW("app.operation.errorCode", std::to_wstring(failure.error));
        if (*text) message += L"\n" + std::wstring(text);
    }
    return message;
}
}

HRESULT ShowTaskDialog(const TASKDIALOGCONFIG* dialog, int* selected,
    int* radioButton, BOOL* verificationChecked)
{
    const auto presentation = BeginDialogPresentation();
    if (!dialog || dialog->cbSize != sizeof(TASKDIALOGCONFIG)) return E_INVALIDARG;
    auto local = *dialog;
    local.hwndParent = ModalOwner(local.hwndParent);
    return TaskDialogIndirect(&local, selected, radioButton, verificationChecked);
}

int ShowMessageBox(HWND owner, const wchar_t* text, const wchar_t* caption,
    UINT type)
{
    if (dialogPresentation && dialogPresentation->queueNotification &&
        (type & MB_TYPEMASK) == MB_OK && !(type & MB_HELP))
    {
        if (text && (type & MB_ICONMASK) == MB_ICONERROR)
            WriteDiagnosticLogEntry(text, DiagnosticLogLevel::Error);
        dialogPresentation->queueNotification(caption ? caption : L"SnowDesktop", text ? text : L"");
        return IDOK;
    }
    const auto presentation = BeginDialogPresentation();
    return MessageBoxW(ModalOwner(owner), text, caption, type);
}

HRESULT ShowModalWindow(IModalWindow* dialog, HWND owner)
{
    const auto presentation = BeginDialogPresentation();
    return dialog ? dialog->Show(ModalOwner(owner)) : E_POINTER;
}

INT_PTR ShowDialog(HINSTANCE instance, const DLGTEMPLATE* dialog, HWND owner,
    DLGPROC procedure, LPARAM parameter)
{
    const auto presentation = BeginDialogPresentation();
    return DialogBoxIndirectParamW(instance, dialog, ModalOwner(owner), procedure, parameter);
}

static void ShowImpl(const Failure& failure, bool log)
{
    if (failure.error == ERROR_CANCELLED || failure.error == static_cast<DWORD>(E_ABORT) ||
        failure.error == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED))) return;
    PresentIfCurrent(failure, [&] {
        const auto message = Describe(failure);
        if (log) WriteDiagnosticLogEntry(message.c_str(), failure.warning
            ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Error);
        if (failure.stillRelevant)
        {
            TASKDIALOGCONFIG dialog{sizeof(dialog)};
            dialog.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION;
            dialog.pszWindowTitle = L"SnowDesktop";
            dialog.pszMainIcon = failure.warning ? TD_WARNING_ICON : TD_ERROR_ICON;
            dialog.pszContent = message.c_str();
            dialog.dwCommonButtons = TDCBF_OK_BUTTON;
            dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&failure);
            dialog.pfCallback = [](HWND window, UINT notification, WPARAM, LPARAM, LONG_PTR data) -> HRESULT {
                const auto& current = *reinterpret_cast<const Failure*>(data);
                if (notification == TDN_TIMER && !ShouldPresent(current))
                    SendMessageW(window, TDM_CLICK_BUTTON, IDOK, 0);
                return S_OK;
            };
            if (SUCCEEDED(ShowTaskDialog(&dialog, nullptr, nullptr, nullptr))) return;
            if (!ShouldPresent(failure)) return;
        }
        ShowMessageBox(nullptr, message.c_str(), L"SnowDesktop", MB_OK |
            (failure.warning ? MB_ICONWARNING : MB_ICONERROR) | MB_SETFOREGROUND);
    });
}

void Show(const Failure& failure)
{
    ShowImpl(failure, true);
}

RecoveryChoice ChooseRecovery(HWND owner, const PersonalizationSettings& appearance,
    const Failure& failure, const wchar_t* continueLabel)
{
    // A modal loop can dispatch another save request. Keep a single decision
    // dialog; the outer save will serialize the latest model after the choice.
    static thread_local bool choosing = false;
    if (choosing) return RecoveryChoice::Cancel;
    choosing = true;
    struct Reset { bool& value; ~Reset() { value = false; } } reset{choosing};
    const auto message = Describe(failure);
    WriteDiagnosticLogEntry(message.c_str(), DiagnosticLogLevel::Warning);
    const int selected = choice_dialog::Show(owner, appearance, {
        L"SnowDesktop", message,
        {{IDRETRY, _LW("app.operation.retry")}, {IDCONTINUE, continueLabel},
            {IDCANCEL, _LW("settings.dialog.cancel")}},
        choice_dialog::Tone::Warning, IDRETRY});
    if (selected == IDRETRY) return RecoveryChoice::Retry;
    return selected == IDCONTINUE ? RecoveryChoice::Continue : RecoveryChoice::Cancel;
}

struct Session::State
{
    DialogPresentation presentation;
    WarningNotifier notify;
    std::mutex mutex;
    std::deque<Failure> pending;
    // Accessed on the presentation thread. Delivery can wait for Explorer
    // without holding up errors or running a nested dialog loop.
    std::deque<std::function<bool()>> notifications;
    ULONGLONG retryNotificationsAt = 0;
    HWND window = nullptr;
    DWORD threadId = GetCurrentThreadId();
    bool closed = false;
    bool presenting = false;
    std::wstring last;
    ULONGLONG lastAt = 0;

    void Enqueue(const Failure& failure)
    {
        // Localization has a UI-thread cache. Workers log identifiers and
        // values; translation occurs only when the UI drains this queue.
        const auto description = std::wstring(failure.messageKey.begin(), failure.messageKey.end()) +
            L": " + failure.detail + L" (error " + std::to_wstring(failure.error) + L")";
        WriteDiagnosticLogEntry(description.c_str(), failure.warning
            ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Error);
        if (failure.presentation == Presentation::LogOnly) return;
        std::lock_guard lock(mutex);
        if (closed) return;
        if (failure.deduplicate)
        {
            const auto now = GetTickCount64();
            if (last == description && now - lastAt < 10000) return;
            last = description;
            lastAt = now;
        }
        // Always log every failure; bound pending UI work during an error storm.
        if (pending.size() < 16) pending.push_back(failure);
        if (window) PostMessageW(window, kDeliver, 0, 0);
        else PostThreadMessageW(threadId, kDeliver, 0, 0);
    }

    void QueueNotification(std::function<bool()> deliver)
    {
        if (notifications.size() < 16)
            notifications.push_back(std::move(deliver));
    }

    void DrainNotifications()
    {
        if (notifications.empty() || GetTickCount64() < retryNotificationsAt) return;
        while (!notifications.empty())
        {
            if (!notifications.front()())
            {
                retryNotificationsAt = GetTickCount64() + kNotificationRetryMs;
                if (window) SetTimer(window, kNotificationRetryTimer, kNotificationRetryMs, nullptr);
                return;
            }
            notifications.pop_front();
        }
        if (retryNotificationsAt && window) KillTimer(window, kNotificationRetryTimer);
        retryNotificationsAt = 0;
    }

    void Drain()
    {
        // MessageBox pumps messages; a nested delivery must not stack dialogs.
        if (presenting) return;
        presenting = true;
        for (;;)
        {
            Failure failure;
            {
                std::lock_guard lock(mutex);
                if (pending.empty()) break;
                failure = std::move(pending.front());
                pending.pop_front();
            }
            if (notify)
            {
                QueueNotification([this, notification = std::move(failure)] {
                    if (!ShouldPresent(notification)) return true;
                    if (notification.presentation == Presentation::Notification)
                        return notify(L"SnowDesktop", Locale::Instance().TrW(notification.messageKey.c_str()),
                            WarningAction::None);
                    return notify(L"SnowDesktop", Describe(notification), notification.warningAction);
                });
            }
            else if (failure.presentation != Presentation::Notification)
                ShowImpl(failure, false);
        }
        DrainNotifications();
        presenting = false;
    }

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_NCCREATE)
            SetWindowLongPtrW(window, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* state = reinterpret_cast<State*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (state && (message == kDeliver ||
            (message == WM_TIMER && wp == kNotificationRetryTimer)))
        {
            state->Drain();
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};

Session::Session(UiAnimationScheduler* animations,
    std::function<void()> flushPresentation,
    WarningNotifier warningNotifier) : state_(std::make_shared<State>())
{
    state_->presentation = {animations, std::move(flushPresentation), dialogPresentation, {}};
    state_->notify = std::move(warningNotifier);
    if (state_->notify)
    {
        state_->presentation.queueNotification = [state = state_.get()](
            std::wstring title, std::wstring message) {
            state->QueueNotification([state, title = std::move(title), message = std::move(message)] {
                return state->notify(title, message, WarningAction::None);
            });
            if (state->window) PostMessageW(state->window, kDeliver, 0, 0);
        };
    }
    dialogPresentation = &state_->presentation;
    WNDCLASSW type{};
    type.lpfnWndProc = State::WindowProc;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"SnowDesktopOperationFeedback";
    RegisterClassW(&type);
    state_->window = CreateWindowExW(0, type.lpszClassName, L"", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, state_.get());
    const std::weak_ptr<State> weak = state_;
    SetReporter([weak](const Failure& failure) {
        if (const auto state = weak.lock()) state->Enqueue(failure);
    });
}

void Session::Drain() { state_->Drain(); }
Session::~Session()
{
    SetReporter({});
    { std::lock_guard lock(state_->mutex); state_->closed = true; }
    if (state_->window) DestroyWindow(state_->window);
    dialogPresentation = state_->presentation.previous;
}
}
