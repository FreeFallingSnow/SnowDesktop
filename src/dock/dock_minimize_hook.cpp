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
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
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

    const HWND window = reinterpret_cast<HWND>(wParam);
    const auto* dockRestore = snowdesktop::dock_source_cloak::restoreCloakContext;
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    const HWND receiver = reinterpret_cast<HWND>(
        GetPropW(window, snowdesktop::dock_minimize::kTargetProperty));
    static thread_local bool notifying = false;
    if (!notifying && process == GetCurrentProcessId() &&
        snowdesktop::dock_minimize::HasLiveOwner(receiver) &&
        IsWindowVisible(window) &&
        ((minimizing && !IsIconic(window)) ||
         (restoring && IsIconic(window) && GetPropW(receiver, minimize::kObserveNativeRestoreProperty) &&
          (!dockRestore || dockRestore->source != window))))
    {
        notifying = true;
        const UINT message = restoring ? minimize::RestoreRequestMessage() : minimize::RequestMessage();
        DWORD deadline = GetTickCount() + snowdesktop::dock_minimize::kRequestTimeoutMs;
        if (!deadline) --deadline; // Zero is reserved for an absent deadline property.
        DWORD_PTR result = 0;
        const bool sent = message && SendMessageTimeoutW(receiver, message, wParam,
                // Allow the host's bounded source-cloak command back into this
                // thread while it prepares the image. notifying prevents a
                // reentrant minimize from creating another host request.
                static_cast<LPARAM>(deadline), SMTO_ABORTIFHUNG,
                snowdesktop::dock_minimize::kRequestTimeoutMs, &result);
        const HANDLE pending = minimizing && sent && result ?
            GetPropW(window, snowdesktop::dock_minimize::kPresentationPendingProperty) : nullptr;
        while (pending && GetPropW(window, snowdesktop::dock_minimize::kPresentationPendingProperty) == pending &&
            GetPropW(window, snowdesktop::dock_minimize::kTargetProperty) == receiver &&
            snowdesktop::dock_minimize::HasLiveOwner(receiver) &&
            IsWindow(reinterpret_cast<HWND>(pending)) &&
            snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()))
        {
            // Preserve the original request on this source thread and its
            // original timeout. Pump only sent messages, as SendMessageTimeout
            // already did, so the host can apply its bounded source cloak.
            // Never remove posted input, timers or another minimize command.
            MSG ignored{};
            PeekMessageW(&ignored, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        }
        if (!sent || (pending &&
            GetPropW(window, snowdesktop::dock_minimize::kPresentationPendingProperty) == pending))
        {
            const UINT cancel = snowdesktop::dock_minimize::CancelMessage();
            if (cancel)
                PostMessageW(receiver, cancel, wParam, static_cast<LPARAM>(deadline));
        }
        notifying = false;
    }
    // Never swallow the original request, even on timeout or host shutdown.
    return CallNextHookEx(nullptr, code, wParam, lParam);
}
