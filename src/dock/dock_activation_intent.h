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
    HWND host_;
    HANDLE permission_ = nullptr;
    bool backgroundRestorePending_ = false;
    static constexpr wchar_t permissionKey[] = L"SnowDesktop.Dock.RestoreActivation";

public:
    explicit ActivationIntent(HWND target, HWND host = nullptr) noexcept
        : target_(window_support::protocol::Capture(target)),
          original_(window_support::protocol::Capture(GetForegroundWindow())),
          started_(GetTickCount()), host_(host) {}
    ActivationIntent(const ActivationIntent&) = delete;
    ActivationIntent& operator=(const ActivationIntent&) = delete;
    ~ActivationIntent() { Revoke(); }

    HWND Target() const noexcept { return window_support::protocol::Window(target_); }
    bool Current() const noexcept { return window_support::protocol::Current(target_); }
    bool AcceptsEvent(DWORD time) const noexcept { return !time || static_cast<LONG>(time - started_) > 0; }
    bool HelperRestore() const noexcept { return permission_ != nullptr; }

    void CancelActivation(bool restorePending) noexcept
    {
        Revoke();
        backgroundRestorePending_ = restorePending;
    }

    bool TakeBackgroundRestore() noexcept
    {
        if (!backgroundRestorePending_ || !Current() || !IsIconic(Target())) return false;
        backgroundRestorePending_ = false;
        return true;
    }

    void Revoke() noexcept
    {
        if (permission_ && GetPropW(host_, permissionKey) == permission_)
            RemovePropW(host_, permissionKey);
        permission_ = nullptr;
        host_ = nullptr;
    }

    // StartRestore does not configure animation targets. Its private, fixed-size
    // request can carry the host identity, a revocable serial and the original
    // foreground in two otherwise unused slots. Never transmit an object address.
    bool AttachToRestore(window_support::protocol::Request& request) noexcept
    {
        namespace wire = window_support::protocol;
        const auto host = wire::Capture(host_);
        if (!Current() || wire::Window(request.target) != Target() ||
            host.thread != GetCurrentThreadId() || host.process != GetCurrentProcessId())
            return false;
        static thread_local UINT_PTR serial = 0;
        if (++serial == 0) ++serial;
        const auto permission = reinterpret_cast<HANDLE>(serial);
        if (!SetPropW(host_, permissionKey, permission)) return false;
        permission_ = permission;
        request.targetCount = 2;
        request.targets[0].identity = host;
        request.targets[0].keepBelow = serial;
        request.targets[1].identity = original_;
        return true;
    }

    static bool MayStartRestore(const window_support::protocol::Request& request)
    {
        namespace wire = window_support::protocol;
        const auto& host = request.targets[0];
        if (request.targetCount != 2 || !host.keepBelow || host.identity.process != request.hostProcess ||
            !wire::Current(host.identity) || !wire::Current(request.target)) return false;
        ActivationIntent intent(wire::Window(request.target));
        intent.original_ = request.targets[1].identity;
        return !intent.Superseded(GetForegroundWindow()) &&
            reinterpret_cast<UINT_PTR>(GetPropW(wire::Window(host.identity), permissionKey)) == host.keepBelow;
    }

    bool Superseded(HWND candidate, DWORD eventTime = 0, bool press = false) const
    {
        namespace wire = window_support::protocol;
        if (!Current()) return true;
        if (!candidate || !AcceptsEvent(eventTime)) return false;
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
