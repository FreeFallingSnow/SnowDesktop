#pragma once

#include "dock_minimize_protocol.h"

namespace snowdesktop::dock_visibility_handoff
{
inline constexpr wchar_t kPresentationProperty[] = L"SnowDesktop.Dock.VisibilityHandoff.Presentation.v1";
inline constexpr wchar_t kSourceProperty[] = L"SnowDesktop.Dock.VisibilityHandoff.Source.v1";
inline constexpr wchar_t kMinimizeProperty[] = L"SnowDesktop.Dock.VisibilityHandoff.Minimize.v1";
inline constexpr wchar_t kRestoreProperty[] = L"SnowDesktop.Dock.VisibilityHandoff.Restore.v1";
inline constexpr wchar_t kTemporaryHideProperty[] = L"SnowDesktop.Dock.VisibilityHandoff.TemporaryHide.v1";

inline HWND PresentationFor(HWND source, DWORD* process = nullptr) noexcept
{
    const auto presentation = reinterpret_cast<HWND>(GetPropW(source, kPresentationProperty));
    DWORD ownerProcess = 0;
    if (!presentation || !GetWindowThreadProcessId(presentation, &ownerProcess) ||
        GetPropW(presentation, kSourceProperty) != source)
        return nullptr;
    if (process) *process = ownerProcess;
    return presentation;
}

inline const wchar_t* RequestProperty(bool minimizing) noexcept
{
    return minimizing ? kMinimizeProperty : kRestoreProperty;
}

inline void Clear(HWND source, HWND presentation) noexcept
{
    if (!presentation) return;
    RemovePropW(presentation, kMinimizeProperty);
    RemovePropW(presentation, kRestoreProperty);
    RemovePropW(presentation, kSourceProperty);
    if (source && GetPropW(source, kPresentationProperty) == presentation)
        RemovePropW(source, kPresentationProperty);
}

inline bool Arm(HWND source, HWND presentation, bool minimizing) noexcept
{
    namespace minimize = dock_minimize;
    const auto receiver = reinterpret_cast<HWND>(GetPropW(source, minimize::kTargetProperty));
    DWORD receiverProcess = 0, presentationProcess = 0;
    if (!minimize::HasLiveOwner(receiver) || GetPropW(source, minimize::kReadyProperty) != receiver ||
        !GetWindowThreadProcessId(receiver, &receiverProcess) ||
        !GetWindowThreadProcessId(presentation, &presentationProcess) ||
        receiverProcess != presentationProcess || !IsWindowVisible(source) ||
        (IsIconic(source) != FALSE) == minimizing)
        return false;
    const HWND existing = PresentationFor(source);
    if (existing && existing != presentation) return false;
    if (!SetPropW(presentation, kSourceProperty, source) ||
        !SetPropW(source, kPresentationProperty, presentation))
    {
        Clear(source, presentation);
        return false;
    }
    RemovePropW(presentation, RequestProperty(!minimizing));
    DWORD expires = GetTickCount() + minimize::kShowDesktopActionTimeoutMs;
    if (!expires) --expires;
    if (SetPropW(presentation, RequestProperty(minimizing), ULongToHandle(expires)))
        return true;
    Clear(source, presentation);
    return false;
}

inline bool HideInProgress(HWND source) noexcept
{
    return GetPropW(source, kTemporaryHideProperty) != nullptr;
}
}
