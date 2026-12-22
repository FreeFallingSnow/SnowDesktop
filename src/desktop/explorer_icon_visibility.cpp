#include "explorer_icon_visibility.h"

#include <commctrl.h>
#include <shlobj.h>
#include <chrono>

#include "common/constants.h"
#include "common/types.h"
#include "common/utils.h"

namespace snowdesktop
{
void ExplorerIconVisibility::Hide(HWND listView) noexcept
{
    restorePending_ = false;
    if (!listView || !IsWindow(listView)) return;
    const bool marked = GetPropW(listView, kHiddenBySnowDesktopProp) != nullptr;
    if (!(GetWindowLongPtrW(listView, GWL_STYLE) & WS_VISIBLE))
    {
        // Recreating the renderer on display expansion normally retains
        // Explorer's hidden ListView. Keep restoration ownership without
        // synchronously asking its busy thread to hide the same window.
        if (marked) hiddenByUs_ = true;
        return;
    }
    // Do not hide a window without leaving recovery evidence behind.
    if (!SetPropW(listView, kHiddenBySnowDesktopProp, reinterpret_cast<HANDLE>(1)))
        return;
    hiddenByUs_ = true;
    ShowWindow(listView, SW_HIDE);
}

void ExplorerIconVisibility::CancelUnmodifiedLabelEdit(HWND listView) const noexcept
{
    if (restorePending_ || !listView || IsWindowVisible(listView) ||
        !GetPropW(listView, kHiddenBySnowDesktopProp))
        return;

    GUITHREADINFO input{sizeof(input)};
    const DWORD thread = GetWindowThreadProcessId(listView, nullptr);
    if (!thread || !GetGUIThreadInfo(thread, &input) ||
        !input.hwndFocus || !IsChild(listView, input.hwndFocus))
        return;

    constexpr UINT flags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(50);
    const auto send = [&](HWND window, UINT message, DWORD_PTR* result) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return remaining > 0 &&
            SendMessageTimeoutW(window, message, 0, 0, flags, static_cast<UINT>(remaining), result) != 0;
    };
    DWORD_PTR editor = 0;
    if (!send(listView, LVM_GETEDITCONTROL, &editor) ||
        reinterpret_cast<HWND>(editor) != input.hwndFocus)
        return;

    DWORD_PTR modified = 0;
    if (!send(input.hwndFocus, EM_GETMODIFY, &modified) ||
        modified)
        return;

    // New+ can leave the hidden desktop editing a label. Finish the untouched
    // edit before activation of the menu so Explorer cannot take focus back.
    send(listView, LVM_CANCELEDITLABEL, nullptr);
}

ExplorerIconVisibility::RestoreResult ExplorerIconVisibility::TryRestore(HWND listView) noexcept
{
    const bool valid = listView && IsWindow(listView);
    const bool marked = valid && GetPropW(listView, kHiddenBySnowDesktopProp) != nullptr;
    if (!restorePending_ && !marked) return RestoreResult::NoRequest;
    restorePending_ = true;
    if (!valid) return RestoreResult::MissingListView;
    // Explorer has a different input queue. Post the request so a busy
    // Shell cannot block shutdown; a later observation acknowledges it.
    if (!IsWindowVisible(listView) && !SetWindowPos(listView, nullptr, 0, 0, 0, 0,
            SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE |
                SWP_ASYNCWINDOWPOS))
        return RestoreResult::ShowFailed;
    if (!IsWindowVisible(listView))
        return RestoreResult::WaitingForVisibility;

    // Explorer uses this separate setting for the desktop arrangement commands.
    SHELLSTATE state{};
    SHGetSetSettings(&state, SSF_HIDEICONS, FALSE);
    if (state.fHideIcons)
    {
        state.fHideIcons = FALSE;
        SHGetSetSettings(&state, SSF_HIDEICONS, TRUE);
        SHGetSetSettings(&state, SSF_HIDEICONS, FALSE);
        if (state.fHideIcons)
            return RestoreResult::ShowSettingNotEnabled;
        if (!IsWindowVisible(listView))
            return RestoreResult::WaitingForVisibility;
    }

    RedrawWindow(listView, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    RemovePropW(listView, kHiddenBySnowDesktopProp);
    hiddenByUs_ = false;
    restorePending_ = false;
    return RestoreResult::Restored;
}
}

void RestoreExplorerIconLayerNow()
{
    snowdesktop::ExplorerIconVisibility visibility;
    visibility.RequestRestore(true);
    visibility.RestoreWhenReady([] { return FindDesktopWindows().listView; });
}
