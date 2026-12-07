#include "explorer_icon_visibility.h"

#include <shlobj.h>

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
    if (!(GetWindowLongPtrW(listView, GWL_STYLE) & WS_VISIBLE) && !marked)
        return;
    // Do not hide a window without leaving recovery evidence behind.
    if (!SetPropW(listView, kHiddenBySnowDesktopProp, reinterpret_cast<HANDLE>(1)))
        return;
    hiddenByUs_ = true;
    ShowWindow(listView, SW_HIDE);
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
