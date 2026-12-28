#include "dock_minimize_protocol.h"
#include "dock_window_source_cloak.h"

#ifndef _WIN64
#include "../taskbar_hook/tray_menu_first_show.h"

extern "C" __declspec(dllexport) LRESULT CALLBACK SnowDesktopTrayHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && lp)
    {
        const auto& message = *reinterpret_cast<const CWPSTRUCT*>(lp);
        if (message.message == RegisterWindowMessageW(snowdesktop::tray::first_show::kArmMessage))
        {
            try { snowdesktop::tray::first_show::Arm(message); }
            catch (...) { /* Keep the original tray gesture available. */ }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}
#endif

namespace
{
void NotifyDockMinimizeHost(HWND window, bool minimizing, bool showDesktopOnly = false) noexcept
{
    namespace minimize = snowdesktop::dock_minimize;
    static thread_local bool notifying = false;
    static thread_local HWND preparedWindow = nullptr;
    static thread_local DWORD preparedAction = 0;
    if (notifying || !IsWindowVisible(window) || (IsIconic(window) != FALSE) == minimizing)
        return;

    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    const HWND receiver = reinterpret_cast<HWND>(GetPropW(window, minimize::kTargetProperty));
    if (process != GetCurrentProcessId() || !minimize::HasLiveOwner(receiver)) return;
    const HWND stateWindow = minimize::ShowDesktopStateWindow(receiver);
    const DWORD minimizeAll = minimizing ? minimize::CurrentMinimizeAllAction(stateWindow) : 0;
    const DWORD action = minimizeAll ? minimizeAll : minimize::CurrentShowDesktopAction(stateWindow);
    const bool showDesktopSlide = action && GetPropW(stateWindow,
        minimizeAll ? minimize::kMinimizeAllEnabledProperty : minimize::kShowDesktopSlideEnabledProperty);
    if (showDesktopOnly && !showDesktopSlide) return;
    if (minimizing && showDesktopSlide && preparedWindow == window && preparedAction == action) return;
    const auto* dockRestore = snowdesktop::dock_source_cloak::restoreCloakContext;
    if (!minimizing && (!action || (dockRestore && dockRestore->source == window))) return;

    const DWORD now = GetTickCount();
    const bool edgeRestore = !minimizing && showDesktopSlide &&
        minimize::CurrentShowDesktopMode(stateWindow) == minimize::ShowDesktopMode::ScreenEdge;
    const DWORD timeout = edgeRestore ? minimize::EdgeRestoreWait(action, now) : minimize::kRequestTimeoutMs;
    if (!timeout) return;
    notifying = true;
    const UINT message = minimizing ? minimize::RequestMessage() : minimize::RestoreRequestMessage();
    DWORD deadline = now + timeout;
    if (!deadline) --deadline; // Zero is reserved for an absent deadline property.
    DWORD_PTR result = 0;
    const bool retryable = edgeRestore && stateWindow == receiver &&
        SetPropW(window, minimize::kRetryableRestoreProperty, ULongToHandle(deadline));
    bool sent = false;
    DWORD remaining = timeout;
    while (message)
    {
        // Leave this thread available for the host's bounded source-cloak request.
        sent = SendMessageTimeoutW(receiver, message, reinterpret_cast<WPARAM>(window),
            static_cast<LPARAM>(deadline), SMTO_ABORTIFHUNG, remaining, &result) != FALSE;
        if (!retryable || !sent || result != minimize::kRetryEdgeRestore) break;

        // A different source is still inside the host's synchronous handoff.
        // Service sent messages only, without extending the original deadline
        // or resubmitting this request into a different Show Desktop action.
        while (GetPropW(receiver, minimize::kActiveRestoreProperty) &&
            (remaining = minimize::EdgeRestoreWait(deadline, GetTickCount())) != 0)
        {
            MSG ignored{};
            PeekMessageW(&ignored, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            MsgWaitForMultipleObjectsEx(0, nullptr, remaining < 2 ? remaining : 2,
                QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        }
        remaining = minimize::EdgeRestoreWait(deadline, GetTickCount());
        if (!remaining || !IsIconic(window) || !IsWindowVisible(window) ||
            GetPropW(window, minimize::kTargetProperty) != receiver ||
            GetPropW(window, minimize::kRetryableRestoreProperty) != ULongToHandle(deadline) ||
            !minimize::HasLiveOwner(receiver) || minimize::CurrentShowDesktopAction(receiver) != action)
            break;
    }
    if (retryable && GetPropW(window, minimize::kRetryableRestoreProperty) == ULongToHandle(deadline))
        RemovePropW(window, minimize::kRetryableRestoreProperty);
    if (minimizing && showDesktopSlide && sent && result)
    {
        preparedWindow = window;
        preparedAction = action;
    }
    const HANDLE pending = minimizing && sent && result ?
        GetPropW(window, minimize::kPresentationPendingProperty) : nullptr;
    while (pending && GetPropW(window, minimize::kPresentationPendingProperty) == pending &&
        GetPropW(window, minimize::kTargetProperty) == receiver && minimize::HasLiveOwner(receiver) &&
        IsWindow(reinterpret_cast<HWND>(pending)) && minimize::RequestIsCurrent(deadline, GetTickCount()))
    {
        // Service only sent messages before continuing the original request.
        MSG ignored{};
        PeekMessageW(&ignored, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
    }
    if (!sent || (pending && GetPropW(window, minimize::kPresentationPendingProperty) == pending))
    {
        const UINT cancel = minimize::CancelMessage();
        if (cancel) PostMessageW(receiver, cancel, reinterpret_cast<WPARAM>(window), static_cast<LPARAM>(deadline));
    }
    notifying = false;
}
}

extern "C" __declspec(dllexport) LRESULT CALLBACK SnowDesktopDockSourceCloakHook(
    int code, WPARAM wParam, LPARAM lParam)
{
    if (code >= 0 && lParam)
    {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        namespace minimize = snowdesktop::dock_minimize;
        const UINT command = minimize::CloakDispatchMessage();
        minimize::CloakRequest request;
        if (command && message->message == command &&
            minimize::ReadForwardedCloakRequest(message->hwnd, reinterpret_cast<HWND>(message->wParam),
                static_cast<DWORD>(message->lParam), request))
        {
            const HWND receiver = reinterpret_cast<HWND>(
                GetPropW(message->hwnd, snowdesktop::dock_minimize::kTargetProperty));
            const auto owner = snowdesktop::dock_source_cloak::RequestOwner(request);
            DWORD receiverProcess = 0;
            GetWindowThreadProcessId(receiver, &receiverProcess);
            if (snowdesktop::dock_minimize::HasLiveOwner(receiver) &&
                (!request.cloak || owner.process == ULongToHandle(receiverProcess)))
                snowdesktop::dock_source_cloak::HandleCommand(
                    message->hwnd, request);
        }
        else if (message->message && message->message == minimize::ObserveCloakMessage())
        {
            const HWND dispatcher = reinterpret_cast<HWND>(message->wParam);
            const HWND source = reinterpret_cast<HWND>(GetPropW(dispatcher, minimize::kForwardedSource));
            const HWND receiver = reinterpret_cast<HWND>(GetPropW(source, minimize::kTargetProperty));
            if (source && minimize::ReadForwardedCloakRequest(source, dispatcher,
                    static_cast<DWORD>(message->lParam), request) &&
                (request.cloak == 1 || request.cloak == minimize::kPrepareRestoreCloak) &&
                minimize::HasLiveOwner(receiver) && GetPropW(message->hwnd, minimize::kTargetProperty) == receiver &&
                GetPropW(message->hwnd, minimize::kCloakDispatcherProperty) == dispatcher &&
                HandleToULong(GetPropW(receiver, minimize::kOwnerProperty)) == request.process)
                snowdesktop::dock_source_cloak::ObserveForeignSource(
                    message->hwnd, source, snowdesktop::dock_source_cloak::RequestOwner(request),
                    static_cast<DWORD>(request.requestId));
        }
        else if (message->message == WM_SYSCOMMAND && (message->wParam & 0xfff0u) == SC_MINIMIZE)
        {
            // For Show Desktop, a sent minimize command can announce the
            // action before the later CBT callback or system observation.
            NotifyDockMinimizeHost(message->hwnd, true, true);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

extern "C" __declspec(dllexport) void CALLBACK SnowDesktopShowDesktopMinimizeEvent(
    HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD eventThread, DWORD)
{
    // Out-of-context delivery is already too late for an animation handoff.
    if (event == EVENT_SYSTEM_MINIMIZESTART && object == OBJID_WINDOW && child == CHILDID_SELF &&
        eventThread == GetCurrentThreadId())
        NotifyDockMinimizeHost(window, true, true);
}

// Runs only in the marked application's window thread. Source cloaking retains
// a recovery timer there; no capture or replacement minimize command runs here.
extern "C" __declspec(dllexport) LRESULT CALLBACK SnowDesktopDockMinimizeHook(
    int code, WPARAM wParam, LPARAM lParam)
{
    if (code != HCBT_MINMAX)
        return CallNextHookEx(nullptr, code, wParam, lParam);

    namespace minimize = snowdesktop::dock_minimize;
    const UINT command = LOWORD(lParam);
    const bool minimizing = minimize::IsMinimizeCommand(command);
    const bool restoring = minimize::IsRestoreCommand(command);
    if (!minimizing && !restoring)
        return CallNextHookEx(nullptr, code, wParam, lParam);

    NotifyDockMinimizeHost(reinterpret_cast<HWND>(wParam), minimizing);
    // Never swallow the original request, even on timeout or host shutdown.
    return CallNextHookEx(nullptr, code, wParam, lParam);
}
