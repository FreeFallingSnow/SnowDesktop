#pragma once

#include "dock/dock_task_window_actions.h"
#include "platform/window_support/window_support_protocol.h"

namespace snowdesktop::dock_window_rules
{
// An activation may be delivered after a restore or after a cross-queue
// foreground request. The original foreground can legitimately persist while
// that work is pending. New input on it, however, is a new selection.
class ActivationIntent
{
    using Identity = window_support::protocol::WindowIdentity;
    Identity target_;
    Identity original_;
    DWORD started_;

public:
    explicit ActivationIntent(HWND target) noexcept
        : target_(window_support::protocol::Capture(target)),
          original_(window_support::protocol::Capture(GetForegroundWindow())),
          started_(GetTickCount()) {}

    HWND Target() const noexcept { return window_support::protocol::Window(target_); }

    bool Superseded(HWND candidate, DWORD eventTime = 0, bool press = false) const
    {
        namespace wire = window_support::protocol;
        if (!wire::Current(target_)) return true;
        if (!candidate || (eventTime && static_cast<LONG>(eventTime - started_) <= 0)) return false;
        const HWND root = GetAncestor(candidate, GA_ROOT);
        if (!root || root == Target()) return false;
        const HWND owner = GetAncestor(root, GA_ROOTOWNER);
        if (owner && owner == GetAncestor(Target(), GA_ROOTOWNER)) return false;
        // A poll can still see the old foreground. A newer foreground event
        // for that same window means it was selected again.
        if (!press && !eventTime && root == wire::Window(original_) && wire::Current(original_)) return false;
        DWORD process = 0;
        if (!GetWindowThreadProcessId(root, &process) || process == GetCurrentProcessId()) return false;
        return IsDockTaskWindow(root) || (owner && owner != root && IsDockTaskWindow(owner));
    }
};
}
