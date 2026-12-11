#include "dock_minimize_protocol.h"
#include "dock_window_source_cloak.h"
#include "dock_window_visibility_handoff.h"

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
constexpr UINT kChangeVisibilityOnly = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
    SWP_NOACTIVATE | SWP_NOOWNERZORDER;

void CALLBACK RecoverWindowVisibility(HWND window, UINT, UINT_PTR timer, DWORD)
{
    namespace handoff = snowdesktop::dock_visibility_handoff;
    KillTimer(window, timer);
    if (GetPropW(window, handoff::kTemporaryHideProperty) != reinterpret_cast<HANDLE>(timer)) return;
    if (!IsWindowVisible(window))
        SetWindowPos(window, nullptr, 0, 0, 0, 0, kChangeVisibilityOnly | SWP_SHOWWINDOW);
    RemovePropW(window, handoff::kTemporaryHideProperty);
}

void SuppressNativeMotion(HWND window, bool minimizing) noexcept
{
    namespace handoff = snowdesktop::dock_visibility_handoff;
    namespace minimize = snowdesktop::dock_minimize;
    DWORD presentationProcess = 0, receiverProcess = 0;
    const HWND presentation = handoff::PresentationFor(window, &presentationProcess);
    const auto receiver = reinterpret_cast<HWND>(GetPropW(window, minimize::kTargetProperty));
    if (!presentation || GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId() ||
        !minimize::HasLiveOwner(receiver) || !GetWindowThreadProcessId(receiver, &receiverProcess) ||
        receiverProcess != presentationProcess || !IsWindowVisible(window) ||
        (IsIconic(window) != FALSE) == minimizing)
        return;
    const auto request = handoff::RequestProperty(minimizing);
    const DWORD expires = HandleToULong(RemovePropW(presentation, request));
    const DWORD remaining = expires - GetTickCount();
    if (!expires || !remaining || remaining > minimize::kShowDesktopActionTimeoutMs ||
        handoff::HideInProgress(window))
        return;

    // The original operation normally shows the window in its requested state.
    // A source-thread timer restores visibility if the application vetoed it.
    const auto recovery = reinterpret_cast<UINT_PTR>(&RecoverWindowVisibility);
    static const bool pinned = [] {
        HMODULE module = nullptr;
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&RecoverWindowVisibility), &module) != FALSE;
    }();
    if (!pinned) return;
    const UINT_PTR timer = SetTimer(window, recovery, 32, RecoverWindowVisibility);
    if (!timer) return;
    if (!SetPropW(window, handoff::kTemporaryHideProperty, reinterpret_cast<HANDLE>(timer)) ||
        !SetWindowPos(window, nullptr, 0, 0, 0, 0, kChangeVisibilityOnly | SWP_HIDEWINDOW))
        RecoverWindowVisibility(window, WM_TIMER, timer, GetTickCount());
}

void NotifyDockMinimizeHost(HWND window, bool minimizing, bool showDesktopOnly = false) noexcept
{
    namespace minimize = snowdesktop::dock_minimize;
    namespace handoff = snowdesktop::dock_visibility_handoff;
    static thread_local bool notifying = false;
    static thread_local HWND preparedWindow = nullptr;
    static thread_local DWORD preparedAction = 0;
    if (notifying || !IsWindowVisible(window) || (IsIconic(window) != FALSE) == minimizing)
        return;
    if (const HWND presentation = handoff::PresentationFor(window);
        presentation && GetPropW(presentation, handoff::RequestProperty(minimizing)))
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

    notifying = true;
    const UINT message = minimizing ? minimize::RequestMessage() : minimize::RestoreRequestMessage();
    DWORD deadline = GetTickCount() + minimize::kRequestTimeoutMs;
    if (!deadline) --deadline; // Zero is reserved for an absent deadline property.
    DWORD_PTR result = 0;
    // Leave this thread available while the host prepares the first frame.
    const bool sent = message && SendMessageTimeoutW(receiver, message, reinterpret_cast<WPARAM>(window),
        static_cast<LPARAM>(deadline), SMTO_ABORTIFHUNG, minimize::kRequestTimeoutMs, &result);
    if (minimizing && showDesktopSlide && sent && result)
    {
        preparedWindow = window;
        preparedAction = action;
    }
    const HANDLE pending = sent && result ?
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
    if (minimizing && (!sent || (pending && GetPropW(window, minimize::kPresentationPendingProperty) == pending)))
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

// The original native command still owns the final visibility and placement.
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

    const auto window = reinterpret_cast<HWND>(wParam);
    NotifyDockMinimizeHost(window, minimizing);
    const LRESULT result = CallNextHookEx(nullptr, code, wParam, lParam);
    if (!result) SuppressNativeMotion(window, minimizing);
    return result;
}
