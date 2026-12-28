#pragma once

#include "taskbar_hook_protocol.h"
#include "taskbar_menu_access.h"
#include <shellapi.h>
#include <cstdint>

namespace snowdesktop::taskbar_hook::native
{
inline constexpr wchar_t kContextMenuProperty[] = L"SnowDesktop.Taskbar.ContextMenu.v1";
inline constexpr wchar_t kMinimizeInputTickProperty[] = L"SnowDesktop.Taskbar.MinimizeInputTick.v1";
inline constexpr wchar_t kAutoHideStateProperty[] = L"SnowDesktop.Taskbar.AutoHideState.v1";
// Diagnostic only. Older taskbar implementations leave this property absent.
inline constexpr wchar_t kAutoHideEvidenceProperty[] = L"SnowDesktop.Taskbar.AutoHideEvidence.v1";
enum class AutoHideEvidence : std::uintptr_t
{
    Unknown, Disabled, InvalidGeometry, Hidden, FreeEdge, Registered, NoOwner, OtherOwner, MonitorChanged,
    HostReserved
};
enum class AutoHideState : std::uintptr_t { Unknown, Ready, Unavailable };
inline AutoHideState ReadAutoHideState(HWND window) noexcept
{
    return static_cast<AutoHideState>(reinterpret_cast<std::uintptr_t>(GetPropW(window, kAutoHideStateProperty)));
}

// Called on the owning window thread. The mapping must outlive the subclass.
using AppBarMessage = UINT_PTR(WINAPI*)(DWORD, PAPPBARDATA);
using CursorPosition = BOOL(WINAPI*)(LPPOINT);
using DwmAttributeWriter = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
// The supplied writer is the retained native trampoline, so an injected
// platform boundary can forward without re-entering the suppression hook.
using CloakWriter = HRESULT(*)(HWND, BOOL, DwmAttributeWriter);
bool Attach(HWND window, SharedState* state, bool classic,
    AppBarMessage appBarMessage = &SHAppBarMessage, CursorPosition cursorPosition = &GetCursorPos,
    CloakWriter cloakWriter = nullptr);
// Restore/detach on the owning window thread before another DLL takes over.
bool Retire(HWND window) noexcept;
bool IsClassicTaskbarPlatform() noexcept;
// Private Explorer hook entry for menus owned by taskbar child windows.
void ObserveMenuMessage(HWND source, UINT message) noexcept;
// Input-delivery boundary used by the native queued-input observer.
void ObserveTaskbarInput(HWND source, DWORD messageTime) noexcept;
}
