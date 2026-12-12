#pragma once

#include <windows.h>
#include <dwmapi.h>

namespace snowdesktop::dock_minimize
{
inline constexpr wchar_t kTargetProperty[] = L"SnowDesktop.Dock.MinimizeTarget.v1";
inline constexpr wchar_t kOwnerProperty[] = L"SnowDesktop.Dock.MinimizeOwner.v1";
inline constexpr wchar_t kRevisionProperty[] = L"SnowDesktop.Dock.MinimizeRevision.v1";
inline constexpr wchar_t kReadyProperty[] = L"SnowDesktop.Dock.MinimizeReady.v1";
inline constexpr wchar_t kTransitionOverrideProperty[] = L"SnowDesktop.Dock.TransitionOverride.v1";
inline constexpr wchar_t kGroupRestorePendingProperty[] = L"SnowDesktop.Dock.GroupRestorePending.v1";
inline constexpr wchar_t kPreparedRestoreProperty[] = L"SnowDesktop.Dock.PreparedRestore.v1";
inline constexpr wchar_t kOutgoingPresentationProperty[] = L"SnowDesktop.Dock.OutgoingPresentation.v1";
inline constexpr wchar_t kPresentationSourceProperty[] = L"SnowDesktop.Dock.PresentationSource.v1";
// A live transition HWND holds the original CBT request only until its first
// frame is acknowledged. Older hosts/hooks simply keep their existing path.
inline constexpr wchar_t kPresentationPendingProperty[] = L"SnowDesktop.Dock.MinimizePresentation.v1";
inline constexpr wchar_t kPresentationDeadlineProperty[] = L"SnowDesktop.Dock.MinimizeDeadline.v1";
inline constexpr wchar_t kRequestMessage[] = L"SnowDesktop.Dock.BeforeMinimize.v1";
inline constexpr wchar_t kCancelMessage[] = L"SnowDesktop.Dock.CancelMinimize.v1";
inline constexpr wchar_t kRestoreRequestMessage[] = L"SnowDesktop.Dock.BeforeNativeRestore.v1";
inline constexpr wchar_t kShowDesktopActionProperty[] = L"SnowDesktop.Dock.ShowDesktopAction.v1";
inline constexpr wchar_t kMinimizeAllActionProperty[] = L"SnowDesktop.Dock.MinimizeAllAction.v1";
inline constexpr wchar_t kMinimizeAllEnabledProperty[] = L"SnowDesktop.Dock.MinimizeAllEnabled.v1";
inline constexpr wchar_t kShowDesktopSlideEnabledProperty[] = L"SnowDesktop.Dock.ShowDesktopSlideEnabled.v1";
inline constexpr wchar_t kShowDesktopStateOwnerProperty[] = L"SnowDesktop.Dock.ShowDesktopStateOwner.v1";
enum class ShowDesktopMode : ULONG { Disabled = 0, FollowMinimize = 2, ScreenEdge = 3 };
inline constexpr DWORD kRequestTimeoutMs = 180;

inline bool HasLiveOwner(HWND receiver) noexcept
{
    DWORD process = 0;
    return receiver && GetWindowThreadProcessId(receiver, &process) && process &&
        GetPropW(receiver, kOwnerProperty) == ULongToHandle(process) &&
        GetPropW(receiver, kRevisionProperty) != nullptr;
}

inline HWND TransitionOverrideOwner(HWND window) noexcept
{
    return reinterpret_cast<HWND>(GetPropW(window, kTransitionOverrideProperty));
}

inline bool HasTransitionOverride(HWND window) noexcept
{
    const HWND owner = TransitionOverrideOwner(window);
    return owner && GetPropW(window, kReadyProperty) == owner &&
        GetPropW(window, kTargetProperty) == owner && HasLiveOwner(owner);
}

inline bool ReleaseTransitionOverride(HWND window, HWND owner) noexcept
{
    if (!owner || TransitionOverrideOwner(window) != owner) return false;
    const BOOL disabled = FALSE;
    if (FAILED(DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof(disabled))))
        return false;
    RemovePropW(window, kTransitionOverrideProperty);
    return true;
}

// DWORD ticks are shared by x86/x64 and deliberately wrap at 49.7 days.
constexpr DWORD RemainingRequestTime(DWORD deadline, DWORD now) noexcept
{
    const DWORD remaining = deadline - now;
    return remaining <= kRequestTimeoutMs ? remaining : 0;
}

constexpr bool RequestIsCurrent(DWORD deadline, DWORD now) noexcept
{
    return RemainingRequestTime(deadline, now) != 0;
}

inline constexpr DWORD kShowDesktopActionTimeoutMs = 650;

inline DWORD CurrentGroupAction(HWND receiver, const wchar_t* property) noexcept
{
    if (!receiver) return 0;
    const DWORD deadline = HandleToULong(GetPropW(receiver, property));
    const DWORD remaining = deadline - GetTickCount();
    return deadline && remaining && remaining <= kShowDesktopActionTimeoutMs ? deadline : 0;
}

inline DWORD CurrentShowDesktopAction(HWND receiver) noexcept
{
    return CurrentGroupAction(receiver, kShowDesktopActionProperty);
}

inline DWORD CurrentMinimizeAllAction(HWND receiver) noexcept
{
    return CurrentGroupAction(receiver, kMinimizeAllActionProperty);
}

inline HWND ShowDesktopStateWindow(HWND receiver) noexcept
{
    const HWND host = reinterpret_cast<HWND>(GetPropW(receiver, kShowDesktopStateOwnerProperty));
    return host ? host : receiver;
}

inline ShowDesktopMode CurrentShowDesktopMode(HWND host) noexcept
{
    return static_cast<ShowDesktopMode>(HandleToULong(GetPropW(host, kShowDesktopSlideEnabledProperty)));
}

inline void ArmGroupAction(HWND receiver, bool minimizeAll) noexcept
{
    if (!receiver) return;
    DWORD deadline = GetTickCount() + kShowDesktopActionTimeoutMs;
    if (!deadline) --deadline;
    RemovePropW(receiver, minimizeAll ? kShowDesktopActionProperty : kMinimizeAllActionProperty);
    SetPropW(receiver, minimizeAll ? kMinimizeAllActionProperty : kShowDesktopActionProperty, ULongToHandle(deadline));
}

inline void ArmShowDesktopAction(HWND receiver) noexcept
{
    ArmGroupAction(receiver, false);
}

inline DWORD CloakSendBudget(HWND owner, DWORD maximum) noexcept
{
    const auto marker = GetPropW(owner, kPresentationDeadlineProperty);
    if (!marker) return maximum;
    const DWORD remaining = RemainingRequestTime(HandleToULong(marker), GetTickCount());
    return remaining < maximum ? remaining : maximum;
}

constexpr bool IsMinimizeCommand(UINT command) noexcept
{
    return command == SW_MINIMIZE || command == SW_SHOWMINIMIZED ||
        command == SW_SHOWMINNOACTIVE || command == SW_FORCEMINIMIZE;
}

constexpr bool IsRestoreCommand(UINT command) noexcept
{
    return command == SW_RESTORE || command == SW_SHOWNORMAL ||
        command == SW_SHOWMAXIMIZED || command == SW_SHOWNOACTIVATE;
}

inline UINT RequestMessage() noexcept
{
    static const UINT message = RegisterWindowMessageW(kRequestMessage);
    return message;
}

inline UINT CancelMessage() noexcept
{
    static const UINT message = RegisterWindowMessageW(kCancelMessage);
    return message;
}

inline UINT RestoreRequestMessage() noexcept
{
    static const UINT message = RegisterWindowMessageW(kRestoreRequestMessage);
    return message;
}
}
