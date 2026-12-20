#include "taskbar_native.h"
#include "taskbar_classic_surface.h"
#include "taskbar_classic_appearance.h"
#include "taskbar_material_render.h"
#include "taskbar_hook_lifecycle.h"
#include "taskbar_autohide_rules.h"
#include "../platform/taskbar_monitor.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <MinHook.h>
#include <algorithm>
#include <climits>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>
#include <cwchar>
#include <vector>

namespace snowdesktop::taskbar_hook::native
{
namespace
{
struct CompositionData { int attribute; void* data; SIZE_T size; };
using SetComposition = BOOL(WINAPI*)(HWND, CompositionData*);
using GetComposition = BOOL(WINAPI*)(HWND, CompositionData*);
using SetDwm = HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD);
SetComposition originalComposition = nullptr;
SetDwm originalDwm = nullptr;
GetComposition getComposition = nullptr;
std::mutex hooksMutex;
RetainedHookSet<2> nativeHooks;
constexpr UINT_PTR kSubclass = 0x5344544e;
constexpr UINT_PTR kTimer = 0x5344544e;
constexpr wchar_t kBeginPowerMenuAccess[] = L"SnowDesktop.Taskbar.BeginPowerMenuAccess.v1";

UINT PowerMenuAccessMessage() noexcept
{
    static const UINT message = RegisterWindowMessageW(kBeginPowerMenuAccess);
    return message;
}

// Reuse the taskbar's existing timer. A display change can drop ABS_AUTOHIDE
// without recreating Shell_TrayWnd. Do not continuously fight a blocked edge.
struct DisplayAutoHideRecovery
{
    ULONGLONG nextCheck = 0, missingSince = 0, healthySince = 0, retryAfter = 0;
    ULONGLONG lastSignal = 0, settleAfter = 0;
    unsigned retries = 0;
    bool attempted = false, finalCheck = false;

    constexpr void Schedule(ULONGLONG now)
    {
        // Keep the first deadline and one trailing check. A stream of
        // notifications must not grant a fresh write budget every four seconds.
        const bool burst = lastSignal && now - lastSignal < 1500;
        lastSignal = now;
        if (nextCheck || burst)
        {
            settleAfter = now + 1500;
            return;
        }
        nextCheck = now + 1500;
        settleAfter = 0;
        finalCheck = false;
        retries = 0;
        retryAfter = missingSince = healthySince = 0;
    }

    constexpr bool Take(ULONGLONG now, bool enabled)
    {
        if (!attempted)
        {
            attempted = true;
            Schedule(now);
            return true;
        }
        if (nextCheck)
        {
            if (now < nextCheck) return false;
            if (settleAfter <= now) settleAfter = 0;
            nextCheck = finalCheck ? 0 : now + 2500;
            finalCheck = true;
            return true;
        }
        if (settleAfter && now >= settleAfter)
        {
            settleAfter = 0;
            missingSince = healthySince = retryAfter = 0;
            retries = 0;
            return true;
        }

        // A late reset can occur without another broadcast. A single good
        // read between failed writes must not replenish the retry budget.
        if (enabled)
        {
            missingSince = 0;
            if (!healthySince) healthySince = now;
            if (now - healthySince >= 5000) { retries = 0; retryAfter = 0; }
            return false;
        }
        healthySince = 0;
        if (!missingSince) missingSince = now;
        if (now - missingSince < 500 || now < retryAfter || retries >= 3) return false;
        retryAfter = now + (retries == 0 ? 2500 : 10000);
        ++retries;
        return true;
    }
};

constexpr bool AutoHideReady(AutoHideEvidence evidence) noexcept
{
    return evidence == AutoHideEvidence::Hidden || evidence == AutoHideEvidence::FreeEdge ||
        evidence == AutoHideEvidence::Registered;
}

struct AutoHideProof
{
    bool confirmed = false;
    ULONGLONG until = 0;

    constexpr bool Accept(AutoHideEvidence evidence, ULONGLONG now, bool cloaked)
    {
        if (AutoHideReady(evidence))
        {
            confirmed = true;
            until = 0;
            return true;
        }
        if (confirmed && cloaked && (evidence == AutoHideEvidence::NoOwner ||
            evidence == AutoHideEvidence::InvalidGeometry))
        {
            if (!until) until = now + 1500;
            if (now < until) return true;
        }
        *this = {};
        return false;
    }
};

struct WindowState
{
    SharedState* mapping = nullptr;
    HANDLE owner = nullptr;
    DWORD ownerId = 0;
    bool classic = false;
    bool primary = false, ownsAutoHide = false, updatingAutoHide = false;
    DisplayAutoHideRecovery displayRecovery;
    DWORD recoverySequence = 0;
    AutoHideProof proof;
    int monitorCount = 0;
    bool verifyCloak = false;
    AppBarMessage appBarMessage = nullptr;
    CursorPosition cursorPosition = &GetCursorPos;
    CloakWriter cloakWriter = nullptr;
    bool detaching = false, updatingCloak = false;
    HMONITOR autoHideMonitor = nullptr;
    TaskbarMaterialEdge autoHideRim = TaskbarMaterialEdge::Top;
    RECT autoHideScreen{};
    LONG autoHideInset = 0;
    ULONGLONG nextOwnerCheck = 0;
    AutoHideEvidence evidence = AutoHideEvidence::Unknown;
    std::mutex mutex;
    bool cloaked = false, styled = false;
    MinimizeProtection minimize;
    StartMenuProtection startMenu;
    UINT timerInterval = 250;
    BOOL restoreCloak = FALSE;
    AccentPolicy restoreAccent{}, accent{};
    bool haveRestoreAccent = false;
    TargetAppearance applied;
    ULONGLONG appearanceRetryTick = 0;
    RECT bounds{};
    TaskbarMaterialEdge edge = TaskbarMaterialEdge::Top;
    ClassicSurface surface;
    HHOOK menuMouseHook = nullptr;
    HHOOK menuMessageHook = nullptr;
    HHOOK inputMessageHook = nullptr;
    // Installed and removed on this taskbar's owner thread, before teardown.
    HWINEVENTHOOK powerMenuEventHook = nullptr;
    bool menuLoop = false;
    ULONGLONG contextMenuUntil = 0;
    DWORD externalMenuToken = 0;
    DWORD contextMenuThread = 0;
    HWND contextMenuPopup = nullptr;
    bool overflowWasVisible = false;
    std::vector<HWND> previousPopups;
    ~WindowState()
    {
        if (menuMouseHook) UnhookWindowsHookEx(menuMouseHook);
        if (menuMessageHook) UnhookWindowsHookEx(menuMessageHook);
        if (inputMessageHook) UnhookWindowsHookEx(inputMessageHook);
        if (owner) CloseHandle(owner);
    }
};
std::mutex windowsMutex;
std::unordered_map<HWND, std::shared_ptr<WindowState>> windows;

std::shared_ptr<WindowState> Find(HWND window)
{
    std::lock_guard lock(windowsMutex);
    const auto found = windows.find(window);
    return found == windows.end() ? nullptr : found->second;
}

std::unique_ptr<const Snapshot> ReadNativeSnapshot(const SharedState* mapping)
{
    // Synchronous window messages can nest on the Explorer thread. Keep the
    // full multi-monitor snapshot off that stack and private to each reader.
    auto snapshot = std::unique_ptr<Snapshot>(new (std::nothrow) Snapshot);
    if (!snapshot || !ReadSharedSnapshot(mapping, *snapshot)) return nullptr;
    return snapshot;
}

bool IsTrayOrigin(HWND source, HWND taskbar)
{
    // Start/Search may temporarily put the bar under a Shell panel host.
    // Its tray descendants still belong to the bar even when GA_ROOT does not.
    if (source && (source == taskbar || IsChild(taskbar, source))) return true;
    const HWND root = source ? GetAncestor(source, GA_ROOT) : nullptr;
    if (!root) return false;
    wchar_t name[96]{};
    GetClassNameW(root, name, static_cast<int>(std::size(name)));
    if (wcscmp(name, L"NotifyIconOverflowWindow") != 0 &&
        wcscmp(name, L"TopLevelWindowForOverflowXamlIsland") != 0) return false;
    DWORD sourceProcess = 0, taskbarProcess = 0;
    GetWindowThreadProcessId(root, &sourceProcess);
    GetWindowThreadProcessId(taskbar, &taskbarProcess);
    return sourceProcess && sourceProcess == taskbarProcess &&
        snowdesktop::taskbar_monitor::Resolve(root) == snowdesktop::taskbar_monitor::ResolveTaskbar(taskbar);
}

bool ReadMenu(DWORD thread, GUITHREADINFO& info)
{
    info = {};
    info.cbSize = sizeof(info);
    return GetGUIThreadInfo(thread, &info) && info.hwndMenuOwner &&
        (info.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE));
}

bool IsPowerUserMenuOwner(HWND window) noexcept
{
    wchar_t name[96]{};
    DWORD process = 0;
    return window && GetWindowThreadProcessId(window, &process) &&
        process == GetCurrentProcessId() &&
        GetClassNameW(window, name, static_cast<int>(std::size(name))) &&
        wcscmp(name, L"LauncherTipWnd") == 0;
}

bool IsVisibleMenuPopup(HWND window)
{
    if (!window || !IsWindowVisible(window)) return false;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!(style & WS_POPUP) || (style & WS_CAPTION) == WS_CAPTION ||
        (extended & WS_EX_TRANSPARENT)) return false;
    wchar_t name[128]{};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    // Revealing the owner makes the taskbar a new, uncloaked WS_POPUP tool
    // window before UIA creates the actual menu. Tracking it as the popup
    // would let the exemption keep itself alive after that menu is dismissed.
    if (wcscmp(name, L"Shell_TrayWnd") == 0 ||
        wcscmp(name, L"Shell_SecondaryTrayWnd") == 0) return false;
    // Win11's native IME menu is a XAML popup with NOACTIVATE and
    // NOREDIRECTIONBITMAP, not TOOLWINDOW, and has no Win32 menu loop.
    if (!(extended & WS_EX_TOOLWINDOW) && wcscmp(name, L"Xaml_WindowedPopupClass") != 0)
        return false;
    if (_wcsicmp(name, L"tooltips_class32") == 0 ||
        wcsstr(name, L"ToolTip") || wcsstr(name, L"Tooltip")) return false;
    DWORD cloak = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak))) && !cloak;
}

std::vector<HWND> VisibleMenuPopups(HWND taskbar)
{
    std::vector<HWND> result;
    const auto collect = [](HWND window, LPARAM value) -> BOOL {
        auto& popups = *reinterpret_cast<std::vector<HWND>*>(value);
        if (IsVisibleMenuPopup(window) && std::find(popups.begin(), popups.end(), window) == popups.end())
            popups.push_back(window);
        return TRUE;
    };
    // Shell XAML popups can be omitted by desktop-wide enumeration while
    // visible. Enumerate the owner's UI thread as well, without scanning
    // other processes' threads or relying on foreground/focus changes.
    if (const DWORD thread = GetWindowThreadProcessId(taskbar, nullptr))
        EnumThreadWindows(thread, collect, reinterpret_cast<LPARAM>(&result));
    EnumWindows(collect, reinterpret_cast<LPARAM>(&result));
    return result;
}

void ArmContextMenu(HWND taskbar, const std::shared_ptr<WindowState>& state)
{
    auto existing = VisibleMenuPopups(taskbar);
    std::lock_guard lock(state->mutex);
    state->previousPopups = std::move(existing);
    state->externalMenuToken = 0;
    state->contextMenuPopup = nullptr;
    state->contextMenuThread = 0;
    state->contextMenuUntil = GetTickCount64() + 1500;
}

bool HasContextMenu(HWND taskbar, const std::shared_ptr<WindowState>& state)
{
    GUITHREADINFO info{};
    const bool threadMenu = ReadMenu(GetWindowThreadProcessId(taskbar, nullptr), info);
    const HWND threadMenuOwner = threadMenu ? info.hwndMenuOwner : nullptr;
    const bool ownedMenu = threadMenu && IsTrayOrigin(threadMenuOwner, taskbar);
    GUITHREADINFO powerMenu{};
    const bool powerMenuVisible = state->primary && ReadMenu(0, powerMenu) &&
        IsPowerUserMenuOwner(powerMenu.hwndMenuOwner);
    bool overflowVisible = false;
    for (const auto* name : {L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland"})
    {
        const HWND overflow = FindWindowW(name, nullptr);
        DWORD cloak = 0;
        if (overflow && IsWindowVisible(overflow) && IsTrayOrigin(overflow, taskbar) &&
            SUCCEEDED(DwmGetWindowAttribute(overflow, DWMWA_CLOAKED, &cloak, sizeof(cloak))) && !cloak)
            overflowVisible = true;
    }
    const ULONGLONG now = GetTickCount64();
    std::lock_guard lock(state->mutex);
    if (overflowVisible && !state->overflowWasVisible && now >= state->contextMenuUntil)
        state->previousPopups = VisibleMenuPopups(taskbar);
    state->overflowWasVisible = overflowVisible;
    if (overflowVisible) state->contextMenuUntil = now + 1500;
    if (state->menuLoop || ownedMenu || powerMenuVisible) return true;
    if (state->contextMenuPopup)
    {
        if (IsVisibleMenuPopup(state->contextMenuPopup)) return true;
        state->contextMenuPopup = nullptr;
        state->contextMenuUntil = 0;
    }
    if (state->contextMenuThread)
    {
        if (ReadMenu(state->contextMenuThread, info)) return true;
        state->contextMenuThread = 0;
        state->contextMenuUntil = 0;
    }
    if (now < state->contextMenuUntil)
    {
        if (threadMenu || ReadMenu(0, info))
            state->contextMenuThread = GetWindowThreadProcessId(
                threadMenu ? threadMenuOwner : info.hwndMenuOwner, nullptr);
        else
        {
            // WPF/WinUI and SnowDesktop menus can use a nonactivating tool
            // popup without entering a Win32 menu loop. Only accept a new
            // popup following an actual tray interaction, on this monitor,
            // belonging to Explorer, the foreground app or our host.
            DWORD foregroundProcess = 0, taskbarProcess = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
            GetWindowThreadProcessId(taskbar, &taskbarProcess);
            for (const HWND popup : VisibleMenuPopups(taskbar))
            {
                if (std::find(state->previousPopups.begin(), state->previousPopups.end(), popup) !=
                    state->previousPopups.end()) continue;
                DWORD process = 0;
                GetWindowThreadProcessId(popup, &process);
                if ((process == foregroundProcess || process == taskbarProcess || process == state->ownerId) &&
                    snowdesktop::taskbar_monitor::Resolve(popup) == snowdesktop::taskbar_monitor::ResolveTaskbar(taskbar))
                {
                    state->contextMenuPopup = popup;
                    break;
                }
            }
        }
        return true;
    }
    return overflowVisible;
}

void HoldClassicMenuPosition(HWND window, const std::shared_ptr<WindowState>& state, WINDOWPOS& position)
{
    if (!state->classic || (position.flags & SWP_NOMOVE) ||
        WaitForSingleObject(state->owner, 0) != WAIT_TIMEOUT) return;
    const auto snapshot = ReadNativeSnapshot(state->mapping);
    if (!snapshot || !snapshot->enabled ||
        !snapshot->suppressTaskbar || snapshot->ownerProcessId != state->ownerId) return;
    const auto target = std::find_if(snapshot->targets, snapshot->targets + snapshot->targetCount,
        [window](const TargetAppearance& value) {
            return value.taskbar == reinterpret_cast<std::uintptr_t>(window);
        });
    if (target == snapshot->targets + snapshot->targetCount || !target->suppressTaskbar ||
        ReadAutoHideState(window) != AutoHideState::Ready ||
        !HasContextMenu(window, state)) return;

    RECT current{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetWindowRect(window, &current) ||
        !GetMonitorInfoW(snowdesktop::taskbar_monitor::ResolveTaskbar(window), &monitor)) return;
    const LONG width = current.right - current.left, height = current.bottom - current.top;
    if (!(position.flags & SWP_NOSIZE) && (position.cx != width || position.cy != height)) return;
    POINT next{position.x, position.y};
    if (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)
        MapWindowPoints(GetParent(window), nullptr, &next, 1);
    const RECT& screen = monitor.rcMonitor;
    const bool currentlyInside = current.left >= screen.left && current.top >= screen.top &&
        current.right <= screen.right && current.bottom <= screen.bottom;
    const bool leavingScreen = next.x < screen.left || next.y < screen.top ||
        next.x + width > screen.right || next.y + height > screen.bottom;
    // Win10 still runs its auto-hide slide when Start gives focus back to the
    // tray, even while DWM cloaking is exempt. Keep the clickable bar in place
    // until the menu handoff ends, without changing global work-area settings.
    // Resizing and moves inside the monitor retain normal Shell behavior.
    if (currentlyInside && leavingScreen) position.flags |= SWP_NOMOVE;
}

LRESULT CALLBACK MenuMouseProc(int code, WPARAM message, LPARAM data) try
{
    if (code == HC_ACTION && data && (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP ||
        message == WM_NCRBUTTONDOWN || message == WM_NCRBUTTONUP))
    {
        const HWND source = reinterpret_cast<const MOUSEHOOKSTRUCT*>(data)->hwnd;
        // Observe the actual Explorer-thread recipient before a tray app opens
        // a menu owned by its own (possibly hidden) foreground window.
        std::vector<std::pair<HWND, std::shared_ptr<WindowState>>> targets;
        { std::lock_guard lock(windowsMutex);
          for (const auto& entry : windows) targets.push_back(entry); }
        for (const auto& [window, state] : targets)
            if (IsTrayOrigin(source, window))
            {
                ArmContextMenu(window, state);
                PostMessageW(window, RegisterWindowMessageW(kApplyMessageName), 0, 0);
            }
    }
    return CallNextHookEx(nullptr, code, message, data);
}
catch (...)
{
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK InputMessageProc(int code, WPARAM removed, LPARAM data) try
{
    if (code == HC_ACTION && removed == PM_REMOVE && data)
    {
        const auto* message = reinterpret_cast<const MSG*>(data);
        if (IsPowerUserMenuHotkey(message->message, message->lParam))
        {
            // A thread hotkey can target Explorer's hidden dispatcher instead
            // of the tray HWND. Establish access before its message is handled.
            std::vector<HWND> taskbars;
            { std::lock_guard lock(windowsMutex);
              for (const auto& [window, state] : windows)
                  if (GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId() &&
                      (state->primary || IsTrayOrigin(message->hwnd, window)))
                      taskbars.push_back(window); }
            for (const HWND taskbar : taskbars) ObserveMenuMessage(taskbar, WM_CONTEXTMENU);
        }
        switch (message->message)
        {
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP:
        case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP:
        case WM_NCRBUTTONDOWN: case WM_NCRBUTTONUP:
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        case WM_POINTERDOWN: case WM_POINTERUP:
            // MSG.time belongs to this operation, before Explorer dispatches it.
            ObserveTaskbarInput(message->hwnd, message->time);
            break;
        }
    }
    return CallNextHookEx(nullptr, code, removed, data);
}
catch (...)
{
    return CallNextHookEx(nullptr, code, removed, data);
}

LRESULT CALLBACK MenuMessageProc(int code, WPARAM wParam, LPARAM lParam) try
{
    if (code >= 0 && lParam)
    {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (message->message == WM_ENTERMENULOOP || message->message == WM_EXITMENULOOP ||
            message->message == WM_CONTEXTMENU)
        {
            // The root subclass already observes its own messages. Keep the
            // child/overflow listener alive after the injection hook is removed.
            if (!Find(message->hwnd)) ObserveMenuMessage(message->hwnd, message->message);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}
catch (...)
{
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

HMONITOR TargetMonitor(const Snapshot& snapshot, HWND window) noexcept
{
    for (LONG i = 0; i < snapshot.targetCount; ++i)
        if (snapshot.targets[i].taskbar == reinterpret_cast<std::uintptr_t>(window))
            return reinterpret_cast<HMONITOR>(snapshot.targets[i].monitor);
    return nullptr;
}

HRESULT WINAPI SetDwmHook(HWND window, DWORD attribute, const void* data, DWORD size)
{
    if (attribute == DWMWA_CLOAK && data && size == sizeof(BOOL))
        if (auto state = Find(window))
        {
            const bool contextMenu = HasContextMenu(window, state);
            const auto snapshot = ReadNativeSnapshot(state->mapping);
            const auto expected = snapshot ? TargetMonitor(*snapshot, window) : nullptr;
            const bool bound = expected && snowdesktop::taskbar_monitor::ResolveTaskbar(window, expected) == expected;
            bool enforce = false;
            {
                std::lock_guard lock(state->mutex);
                if (state->cloaked)
                {
                    state->restoreCloak = *static_cast<const BOOL*>(data);
                    // Observe a newly opened panel before the posted apply
                    // message arrives, so Explorer's own reveal is not blocked.
                    enforce = bound && snapshot->ownerProcessId == state->ownerId &&
                        (ShouldSuppressTaskbar(*snapshot, reinterpret_cast<std::uintptr_t>(window),
                                GetTickCount64(), state->startMenu.suppress) ||
                            (state->minimize.active && state->minimize.sequence == snapshot->minimizeSequence &&
                                snapshot->minimizeCancelled != snapshot->minimizeSequence &&
                                ProtectsTaskbarMinimize(*snapshot, reinterpret_cast<std::uintptr_t>(window)))) &&
                        WaitForSingleObject(state->owner, 0) == WAIT_TIMEOUT && !contextMenu;
                }
            }
            if (enforce && ReadAutoHideState(window) != AutoHideState::Unavailable && !hookInstanceRetired.load())
            {
                const BOOL cloak = TRUE;
                return originalDwm(window, attribute, &cloak, sizeof(cloak));
            }
        }
    return originalDwm(window, attribute, data, size);
}

BOOL WINAPI SetCompositionHook(HWND window, CompositionData* data)
{
    if (data && data->attribute == 19 && data->data && data->size == sizeof(AccentPolicy))
        if (auto state = Find(window))
        {
            bool enforce = false;
            AccentPolicy policy;
            {
                std::lock_guard lock(state->mutex);
                if (state->styled)
                {
                    state->restoreAccent = *static_cast<const AccentPolicy*>(data->data);
                    state->haveRestoreAccent = true;
                    policy = state->accent;
                    enforce = state->mapping->ownerProcessId == state->ownerId &&
                        state->mapping->enabled && state->mapping->appearanceEnabled &&
                        WaitForSingleObject(state->owner, 0) == WAIT_TIMEOUT;
                }
            }
            if (enforce && !hookInstanceRetired.load())
            {
                CompositionData replacement{19, &policy, sizeof(policy)};
                return originalComposition(window, &replacement);
            }
        }
    return originalComposition(window, data);
}

bool InstallHooks(bool classic)
{
    std::lock_guard lock(hooksMutex);
    const auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* entry = reinterpret_cast<void*>(&DwmSetWindowAttribute);
    if (!nativeHooks.Contains(entry))
    {
        if (MH_CreateHook(entry, reinterpret_cast<void*>(&SetDwmHook),
                reinterpret_cast<void**>(&originalDwm)) != MH_OK ||
            !nativeHooks.Remember(entry)) return false;
    }
    if (classic)
    {
        const auto user = GetModuleHandleW(L"user32.dll");
        entry = reinterpret_cast<void*>(GetProcAddress(user, "SetWindowCompositionAttribute"));
        getComposition = reinterpret_cast<GetComposition>(GetProcAddress(user, "GetWindowCompositionAttribute"));
        if (!entry) return false;
        if (!nativeHooks.Contains(entry) &&
            (MH_CreateHook(entry, reinterpret_cast<void*>(&SetCompositionHook),
                reinterpret_cast<void**>(&originalComposition)) != MH_OK ||
             !nativeHooks.Remember(entry))) return false;
    }
    return nativeHooks.Enable([](void* target, bool enable) noexcept {
        const auto result = enable ? MH_EnableHook(target) : MH_DisableHook(target);
        return result == MH_OK || result == (enable ? MH_ERROR_ENABLED : MH_ERROR_DISABLED);
    });
}

bool StopHooks()
{
    std::lock_guard lock(hooksMutex);
    return nativeHooks.Disable([](void* target, bool) noexcept {
        const auto result = MH_DisableHook(target);
        return result == MH_OK || result == MH_ERROR_DISABLED;
    });
}

TargetAppearance Resolve(HWND window, const Snapshot& snapshot)
{
    for (LONG index = 0; index < snapshot.targetCount; ++index)
        if (snapshot.targets[index].taskbar == reinterpret_cast<std::uintptr_t>(window))
            return snapshot.targets[index];
    TargetAppearance result;
    result.enabled = snapshot.defaultEnabled;
    result.style = snapshot.style;
    result.red = snapshot.red; result.green = snapshot.green; result.blue = snapshot.blue;
    result.alpha = snapshot.alpha; result.borderRed = snapshot.borderRed;
    result.borderGreen = snapshot.borderGreen; result.borderBlue = snapshot.borderBlue;
    result.borderAlpha = snapshot.borderAlpha; result.gradient = snapshot.gradient;
    result.edge = snapshot.edge;
    return result;
}

void RestoreAppearance(HWND window, const std::shared_ptr<WindowState>& state)
{
    AccentPolicy accent;
    bool wasStyled, restoreAccent;
    {
        std::lock_guard lock(state->mutex);
        wasStyled = std::exchange(state->styled, false);
        accent = state->restoreAccent;
        restoreAccent = state->haveRestoreAccent;
    }
    state->surface.Reset();
    if (wasStyled)
    {
        if (restoreAccent)
        {
            CompositionData data{19, &accent, sizeof(accent)};
            originalComposition(window, &data);
        }
        // Ask Explorer to reconstruct its native material for the current
        // system theme, including changes made while our override was active.
        PostMessageW(window, WM_DWMCOMPOSITIONCHANGED, 0, 0);
        InvalidateRect(window, nullptr, TRUE);
    }
}

HRESULT WriteCloak(HWND window, const std::shared_ptr<WindowState>& state, BOOL cloak, bool restoring)
{
    if (state->updatingCloak) return HRESULT_FROM_WIN32(ERROR_BUSY);
    state->updatingCloak = true;
    struct ResetFlag { bool& flag; ~ResetFlag() { flag = false; } } reset{state->updatingCloak};
    HRESULT result = state->cloakWriter ? state->cloakWriter(window, cloak, originalDwm) :
        originalDwm(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
    if (SUCCEEDED(result) && restoring)
    {
        DWORD observed = 0;
        result = DwmGetWindowAttribute(window, DWMWA_CLOAKED, &observed, sizeof(observed));
        if (SUCCEEDED(result) && ((observed & DWM_CLOAKED_APP) != 0) != (cloak != FALSE))
            result = HRESULT_FROM_WIN32(ERROR_RETRY);
    }
    AutoHideTraceRecord record;
    record.tick = GetTickCount64(); record.kind = AutoHideTraceKind::CloakWrite;
    record.threadId = GetCurrentThreadId(); record.taskbar = reinterpret_cast<std::uintptr_t>(window);
    record.request = cloak; record.flags = result;
    AppendAutoHideTrace(state->mapping->autoHideTrace, record);
    return result;
}

bool Restore(HWND window, const std::shared_ptr<WindowState>& state)
{
    BOOL cloak;
    bool wasCloaked;
    {
        std::lock_guard lock(state->mutex);
        wasCloaked = state->cloaked;
        cloak = state->restoreCloak;
    }
    RestoreAppearance(window, state);
    if (!wasCloaked) return true;
    const HRESULT result = WriteCloak(window, state, cloak, true);
    if (FAILED(result))
    {
        // The cloak lives in Explorer, beyond the host's lifetime. Keep its
        // ownership until restoration is confirmed so the timer can retry.
        InterlockedExchange(&state->mapping->suppressionStatus, kStatusFailed);
        return false;
    }
    { std::lock_guard lock(state->mutex); state->cloaked = false; }
    return true;
}

// Shell can temporarily expose two primary windows on different threads.
// Never wait inside a Shell call that can pump a message to the other thread.
std::atomic_flag autoHideBusy = ATOMIC_FLAG_INIT;

bool UpdateAutoHide(HWND window, const std::shared_ptr<WindowState>& state, bool requested,
    bool destroying = false, const Snapshot* snapshot = nullptr)
{
    if (!state->primary) return true;
    auto& mapping = *state->mapping;
    const LONG generation = mapping.generation;
    if (snapshot && generation != snapshot->generation) return false;
    const auto authoritative = [&] {
        return mapping.primaryTaskbar == reinterpret_cast<std::uintptr_t>(window) ||
            (!mapping.primaryTaskbar && !requested && state->ownsAutoHide);
    };
    if (!authoritative())
    {
        state->ownsAutoHide = false;
        state->displayRecovery = {};
        return !requested;
    }
    const bool ownerAlive = WaitForSingleObject(state->owner, 0) == WAIT_TIMEOUT;
    if (!requested && mapping.enabled && mapping.suppressTaskbar &&
        ((destroying && ownerAlive) || mapping.ownerProcessId != state->ownerId))
        return true; // Keep the original preference for the replacing taskbar.
    if (!requested)
    {
        state->displayRecovery = {};
        state->monitorCount = 0;
        if (mapping.autoHideRestore < 0) return true;
    }
    else
    {
        const int count = GetSystemMetrics(SM_CMONITORS);
        if (count > 0 && state->monitorCount && count != state->monitorCount)
            state->displayRecovery.Schedule(GetTickCount64());
        if (count > 0) state->monitorCount = count;
        // Win10 pumps sent messages inside TrayUI::OnCreate. Delay every
        // possible write (including late recovery) until Shell is ready.
        if (state->classic && !state->ownsAutoHide)
        {
            DWORD shellProcess = 0;
            if (!IsWindowVisible(window) ||
                !GetWindowThreadProcessId(GetShellWindow(), &shellProcess) ||
                shellProcess != GetCurrentProcessId()) return false;
        }
    }
    if (state->updatingAutoHide || autoHideBusy.test_and_set()) return false;
    state->updatingAutoHide = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; autoHideBusy.clear(); }
    } reset{state->updatingAutoHide};
    const auto valid = [&] {
        return (!(generation & 1) || (!requested && !ownerAlive)) &&
            generation == mapping.generation && authoritative() &&
            (!requested || (!state->detaching && mapping.enabled && mapping.suppressTaskbar &&
                mapping.ownerProcessId == state->ownerId));
    };
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    const UINT_PTR current = state->appBarMessage(ABM_GETSTATE, &data);
    if (!valid()) return false;
    const bool enabled = (current & ABS_AUTOHIDE) != 0;
    if (requested && !enabled && state->classic && !IsWindowVisible(window)) return false;
    if (requested)
    {
        InterlockedCompareExchange(&mapping.autoHideRestore, enabled ? TRUE : FALSE, -1);
        state->ownsAutoHide = true;
    }
    const LONG restore = mapping.autoHideRestore;
    if (!requested && restore < 0) return true;
    const bool wanted = requested || restore == TRUE;
    bool applied = enabled == wanted;
    if ((!requested || state->displayRecovery.Take(GetTickCount64(), enabled)) && !applied)
    {
        if (!valid() || (!requested && restore != mapping.autoHideRestore)) return false;
        data.lParam = static_cast<LPARAM>(wanted ? current | ABS_AUTOHIDE :
            current & ~static_cast<UINT_PTR>(ABS_AUTOHIDE));
        state->appBarMessage(ABM_SETSTATE, &data);
        // ABM_SETSTATE always returns TRUE. Recheck ownership after nested messages.
        if (!valid()) return false;
        applied = ((state->appBarMessage(ABM_GETSTATE, &data) & ABS_AUTOHIDE) != 0) == wanted;
        if (!valid()) return false;
    }
    if (applied && !requested)
    {
        if (InterlockedCompareExchange(&mapping.autoHideRestore, -1, restore) != restore) return false;
        state->ownsAutoHide = false;
    }
    InterlockedExchange(&mapping.autoHideStatus,
        !applied ? kStatusFailed : requested ? kStatusApplied : kStatusIdle);
    return applied;
}

// The material rim faces the desktop, opposite the registered appbar edge.
constexpr UINT AutoHideEdge(TaskbarMaterialEdge rim) noexcept
{
    switch (rim)
    {
    case TaskbarMaterialEdge::Top: return ABE_BOTTOM;
    case TaskbarMaterialEdge::Bottom: return ABE_TOP;
    case TaskbarMaterialEdge::Left: return ABE_RIGHT;
    case TaskbarMaterialEdge::Right: return ABE_LEFT;
    }
    return UINT_MAX;
}

constexpr AutoHideEvidence AutoHideOwner(UINT_PTR window, UINT_PTR owner) noexcept
{
    if (!owner) return AutoHideEvidence::NoOwner;
    return owner == window ? AutoHideEvidence::Registered : AutoHideEvidence::OtherOwner;
}

AutoHideEvidence ConfirmNativeAutoHide(HWND window, WindowState& state, HMONITOR monitor,
    const RECT& rect, const MONITORINFO& info, bool enabled)
{
    if (!enabled || !monitor || IsRectEmpty(&rect) || IsRectEmpty(&info.rcMonitor) || IsRectEmpty(&info.rcWork))
    {
        if (!enabled || !monitor || monitor != state.autoHideMonitor ||
            !EqualRect(&info.rcMonitor, &state.autoHideScreen))
        {
            state.autoHideMonitor = nullptr;
            state.proof = {};
        }
        state.nextOwnerCheck = 0;
        return enabled ? AutoHideEvidence::InvalidGeometry : AutoHideEvidence::Disabled;
    }
    const auto rim = ResolveTaskbarMaterialEdge(rect, info.rcMonitor);
    const UINT edge = AutoHideEdge(rim);
    const auto& screen = info.rcMonitor;
    const auto& work = info.rcWork;
    const LONG inset = edge == ABE_BOTTOM ? screen.bottom - work.bottom :
        edge == ABE_TOP ? work.top - screen.top :
        edge == ABE_RIGHT ? screen.right - work.right : work.left - screen.left;
    if (monitor != state.autoHideMonitor || rim != state.autoHideRim ||
        !EqualRect(&screen, &state.autoHideScreen))
    {
        state.proof = {};
        state.autoHideMonitor = monitor;
        state.autoHideRim = rim;
        state.autoHideScreen = screen;
        state.nextOwnerCheck = 0;
    }
    if (inset != state.autoHideInset)
    {
        state.autoHideInset = inset;
        state.nextOwnerCheck = 0;
    }
    // A reservation on another edge does not invalidate a witnessed slide.
    const LONG revealStrip = std::max(2L, static_cast<LONG>((2 * GetDpiForWindow(window) + 95) / 96));
    if (IsAutoHiddenTaskbar(rect, screen, revealStrip))
    {
        // A witnessed slide covers the reveal animation, but must not mask a
        // later owner change indefinitely when the bar stays on screen.
        state.nextOwnerCheck = GetTickCount64() + 5000;
        return AutoHideEvidence::Hidden;
    }
    if (!inset) return AutoHideEvidence::FreeEdge;

    // The Dock itself may reserve this edge. After a display change Explorer
    // can already own auto-hide here without performing another visible slide.
    // Only trust this exact HWND. A missing owner is not proof of auto-hide.
    const auto now = GetTickCount64();
    if (now < state.nextOwnerCheck) return state.evidence;
    state.nextOwnerCheck = now + 5000;
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.uEdge = edge;
    data.rc = screen;
    state.updatingAutoHide = true;
    struct ResetFlag { bool& flag; ~ResetFlag() { flag = false; } } reset{state.updatingAutoHide};
    const auto owner = state.appBarMessage(ABM_GETAUTOHIDEBAREX, &data);
    // Shell calls can pump a nested display change. Discard the old reply.
    if (!state.nextOwnerCheck) return AutoHideEvidence::InvalidGeometry;
    return AutoHideOwner(reinterpret_cast<UINT_PTR>(window), owner);
}

LRESULT CALLBACK Subclass(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

bool Detach(HWND window, const std::shared_ptr<WindowState>& state, bool destroying = false)
{
    state->detaching = true;
    if (!destroying && (state->updatingCloak || state->updatingAutoHide)) return false;
    if (state->powerMenuEventHook)
    {
        // UnhookWinEvent must run on the thread that installed it.
        UnhookWinEvent(state->powerMenuEventHook);
        state->powerMenuEventHook = nullptr;
    }
    const bool cloakRestored = Restore(window, state);
    // If Shell has not accepted the restore yet, retain the owner-thread timer
    // to retry after normal shutdown or owner death. Never retain a dead HWND.
    const bool autoHideRestored = UpdateAutoHide(window, state, false, destroying);
    if ((!cloakRestored || !autoHideRestored) && !destroying) return false;
    KillTimer(window, kTimer);
    RemoveWindowSubclass(window, Subclass, kSubclass);
    RemovePropW(window, kAttachedProperty);
    RemovePropW(window, kContextMenuProperty);
    RemovePropW(window, kMinimizeInputTickProperty);
    RemovePropW(window, kAutoHideStateProperty);
    RemovePropW(window, kAutoHideEvidenceProperty);
    RemovePropW(window, snowdesktop::taskbar_monitor::kBoundMonitor);
    std::lock_guard lock(windowsMutex);
    windows.erase(window);
    return !windows.empty() || StopHooks();
}

bool Update(HWND window, const std::shared_ptr<WindowState>& state, bool force)
{
    if (state->updatingAutoHide || state->updatingCloak) return true;
    if (state->detaching || WaitForSingleObject(state->owner, 0) != WAIT_TIMEOUT)
    {
        Detach(window, state);
        return false;
    }
    const auto snapshotStorage = ReadNativeSnapshot(state->mapping);
    if (!snapshotStorage) return true;
    const auto& snapshot = *snapshotStorage;
    if (!snapshot.enabled || snapshot.ownerProcessId != state->ownerId)
    {
        Detach(window, state);
        return false;
    }
    if (state->recoverySequence != snapshot.recoverySequence)
    {
        state->recoverySequence = snapshot.recoverySequence;
        state->verifyCloak = true;
        state->nextOwnerCheck = 0;
        if (state->primary && snapshot.suppressTaskbar) state->displayRecovery.Schedule(GetTickCount64());
    }
    const bool autoHideApplied = UpdateAutoHide(window, state, snapshot.suppressTaskbar, false, &snapshot);
    if (state->detaching || state->mapping->generation != snapshot.generation) return !state->detaching;
    const bool contextMenu = HasContextMenu(window, state);
    if (contextMenu) SetPropW(window, kContextMenuProperty, reinterpret_cast<HANDLE>(1));
    else RemovePropW(window, kContextMenuProperty);
    RECT rect{};
    POINT cursor{};
    MONITORINFO monitor{sizeof(monitor)};
    const auto expected = TargetMonitor(snapshot, window);
    const auto monitorHandle = snowdesktop::taskbar_monitor::ResolveTaskbar(window, expected);
    const bool bound = expected && expected == monitorHandle;
    const bool boundsValid = GetMonitorInfoW(monitorHandle, &monitor) && GetWindowRect(window, &rect);
    if (bound && boundsValid && GetPropW(window, snowdesktop::taskbar_monitor::kBoundMonitor) != expected)
        SetPropW(window, snowdesktop::taskbar_monitor::kBoundMonitor, expected);
    else if (!bound)
        RemovePropW(window, snowdesktop::taskbar_monitor::kBoundMonitor);
    const bool geometryValid = boundsValid && state->cursorPosition(&cursor);
    const HWND source = reinterpret_cast<HWND>(snapshot.minimizeSource);
    const bool sourceMinimized = source && (!IsWindow(source) || IsIconic(source) || !IsWindowVisible(source));
    const MinimizeProtectionInput protection{
        snapshot.minimizeSequence, snapshot.minimizeStarted, GetTickCount64(),
        bound && geometryValid && ProtectsTaskbarMinimize(snapshot, reinterpret_cast<std::uintptr_t>(window)),
        snapshot.minimizeCancelled == snapshot.minimizeSequence,
        contextMenu || (geometryValid && IsTaskbarRevealEdge(rect, monitor.rcMonitor, cursor)),
        sourceMinimized, geometryValid && IsAutoHiddenTaskbar(rect, monitor.rcMonitor)};
    const bool startLease = snapshot.dockStartMenuUntil > protection.now &&
        snapshot.dockStartMenuUntil - protection.now <= 3000;
    const bool permanent = snapshot.suppressTaskbar &&
        std::any_of(snapshot.targets, snapshot.targets + snapshot.targetCount, [window](const auto& target) {
            return target.taskbar == reinterpret_cast<std::uintptr_t>(window) && target.suppressTaskbar;
        });
    bool nativeAutoHide = bound && permanent && autoHideApplied;
    if (nativeAutoHide && !state->primary)
    {
        APPBARDATA data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        state->updatingAutoHide = true;
        nativeAutoHide = (state->appBarMessage(ABM_GETSTATE, &data) & ABS_AUTOHIDE) != 0;
        state->updatingAutoHide = false;
    }
    const auto confirmation = ConfirmNativeAutoHide(window, *state,
        monitorHandle, rect, monitor, nativeAutoHide);
    if (state->detaching) return false;
    if (state->mapping->generation != snapshot.generation)
    {
        state->nextOwnerCheck = 0;
        return true;
    }
    const auto evidence = !permanent ? AutoHideEvidence::Unknown :
        !bound ? AutoHideEvidence::MonitorChanged : confirmation;
    if (state->evidence != evidence)
    {
        state->evidence = evidence;
        if (!permanent) RemovePropW(window, kAutoHideEvidenceProperty);
        else SetPropW(window, kAutoHideEvidenceProperty, reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(evidence)));
    }
    const bool autoHideReady = state->proof.Accept(evidence, GetTickCount64(), state->cloaked);
    if (state->proof.until && state->nextOwnerCheck)
        state->nextOwnerCheck = std::min(state->nextOwnerCheck, GetTickCount64() + 250);
    const auto autoHideState = !permanent ? AutoHideState::Unknown :
        autoHideReady ? AutoHideState::Ready : AutoHideState::Unavailable;
    if (autoHideState != ReadAutoHideState(window))
    {
        if (autoHideState == AutoHideState::Unknown) RemovePropW(window, kAutoHideStateProperty);
        else SetPropW(window, kAutoHideStateProperty, reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(autoHideState)));
    }
    bool temporary = false, temporaryChanged = false, protectStart = false;
    {
        std::lock_guard lock(state->mutex);
        const bool wasActive = state->minimize.active;
        temporary = state->minimize.Update(protection);
        temporaryChanged = temporary != wasActive;
        protectStart = state->startMenu.Update(startLease, permanent && autoHideReady, geometryValid,
            geometryValid && IsTaskbarRevealEdge(rect, monitor.rcMonitor, cursor), cursor, protection.now);
    }
    if (temporaryChanged)
    {
        AutoHideTraceRecord record;
        record.tick = protection.now;
        record.kind = AutoHideTraceKind::Protection;
        record.threadId = GetCurrentThreadId();
        record.taskbar = reinterpret_cast<std::uintptr_t>(window);
        record.foreground = reinterpret_cast<std::uintptr_t>(GetForegroundWindow());
        record.rect = rect;
        record.cursor = cursor;
        record.geometryValid = geometryValid;
        record.flags = temporary ? 1 : 0;
        record.request = snapshot.minimizeSequence;
        AppendAutoHideTrace(state->mapping->autoHideTrace, record);
    }
    const UINT interval = temporary || (startLease && protectStart) ? 50 : 250;
    if (interval != state->timerInterval)
    {
        if (SetTimer(window, kTimer, interval, nullptr)) state->timerInterval = interval;
    }
    const bool suppress = bound && (!permanent || autoHideReady) && (ShouldSuppressTaskbar(snapshot, reinterpret_cast<std::uintptr_t>(window),
        protection.now, protectStart) || temporary) && !contextMenu;
    bool cloakChanged = false, repairCloak = false;
    BOOL restoreCloak = FALSE;
    {
        std::lock_guard lock(state->mutex);
        // Explorer/DWM can drop the application cloak while retaining the
        // same HWND. Confirm only on control refresh, not every timer tick.
        if (std::exchange(state->verifyCloak, false) && permanent && suppress && state->cloaked)
        {
            DWORD actual = 0;
            repairCloak = SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &actual, sizeof(actual))) &&
                !(actual & DWM_CLOAKED_APP);
        }
        if (suppress != state->cloaked)
        {
            if (suppress)
            {
                DWORD previous = 0;
                if (FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &previous, sizeof(previous))))
                {
                    InterlockedExchange(&state->mapping->suppressionStatus, kStatusFailed);
                    return true;
                }
                state->restoreCloak = (previous & DWM_CLOAKED_APP) != 0;
            }
            restoreCloak = state->restoreCloak;
            state->cloaked = suppress;
            cloakChanged = true;
        }
    }
    if (cloakChanged || repairCloak)
    {
        const BOOL value = suppress ? TRUE : restoreCloak;
        const HRESULT result = WriteCloak(window, state, value, !suppress);
        InterlockedExchange(&state->mapping->suppressionStatus,
            FAILED(result) ? kStatusFailed : (snapshot.suppressTaskbar ? kStatusApplied : kStatusIdle));
        if (FAILED(result) && cloakChanged)
        {
            std::lock_guard lock(state->mutex);
            state->cloaked = !suppress;
        }
    }

    const auto style = Resolve(window, snapshot);
    HIGHCONTRASTW contrast{sizeof(contrast)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    const bool styled = state->classic && snapshot.appearanceEnabled && style.enabled &&
        !(contrast.dwFlags & HCF_HIGHCONTRASTON);
    bool wasStyled;
    { std::lock_guard lock(state->mutex); wasStyled = state->styled; }
    if (!styled)
    {
        state->appearanceRetryTick = 0;
        if (wasStyled) RestoreAppearance(window, state);
        if (state->classic) InterlockedExchange(&state->mapping->status, kStatusApplied);
    }
    if (styled && (!state->appearanceRetryTick || GetTickCount64() >= state->appearanceRetryTick ||
            !(style == state->applied)))
    {
        RECT bounds{};
        GetClientRect(window, &bounds);
        const auto edge = ResolveTaskbarMaterialEdge(window);
        if (force || !wasStyled || !(style == state->applied) || !EqualRect(&bounds, &state->bounds) ||
            edge != state->edge)
        {
            AccentPolicy policy = MakeClassicTaskbarPolicy(style);
            if (!wasStyled && getComposition)
            {
                AccentPolicy nativeAccent;
                CompositionData query{19, &nativeAccent, sizeof(nativeAccent)};
                if (getComposition(window, &query))
                { std::lock_guard lock(state->mutex);
                  state->restoreAccent = nativeAccent; state->haveRestoreAccent = true; }
            }
            { std::lock_guard lock(state->mutex); state->accent = policy; state->styled = true; }
            CompositionData data{19, &policy, sizeof(policy)};
            bool materialApplied = originalComposition(window, &data) != FALSE;
            if (!materialApplied && policy.state == 4)
            {
                policy = MakeClassicAccentPolicy(style, false);
                { std::lock_guard lock(state->mutex); state->accent = policy; }
                materialApplied = originalComposition(window, &data) != FALSE;
            }
            const HRESULT result = materialApplied ? state->surface.Draw(window, style) : E_FAIL;
            state->applied = style;
            state->bounds = bounds;
            state->edge = edge;
            InterlockedExchange(&state->mapping->status, FAILED(result) ? kStatusFailed : kStatusApplied);
            if (FAILED(result))
            {
                // A competing composition target or device failure must not
                // release suppression. Restore native material and retry with
                // a bounded cadence (or immediately after an appearance edit).
                state->appearanceRetryTick = GetTickCount64() + 10000;
                RestoreAppearance(window, state);
            }
            else state->appearanceRetryTick = 0;
        }
    }
    if (styled && FAILED(state->surface.Synchronize(window)))
        InterlockedExchange(&state->mapping->status, kStatusFailed);
    if (!snapshot.suppressTaskbar && !HasMinimizeProtection(snapshot) && !styled && !state->classic)
    { Detach(window, state); return false; }
    return true;
}

void CALLBACK PowerMenuEventProc(HWINEVENTHOOK, DWORD event, HWND source,
    LONG, LONG, DWORD eventThread, DWORD) try
{
    if (hookInstanceRetired.load() ||
        (event != EVENT_SYSTEM_MENUSTART && event != EVENT_SYSTEM_MENUPOPUPSTART)) return;
    GUITHREADINFO info{};
    HWND owner = ReadMenu(eventThread, info) ? info.hwndMenuOwner : nullptr;
    if (!IsPowerUserMenuOwner(owner)) owner = source;
    if (!IsPowerUserMenuOwner(owner)) owner = source ? GetWindow(source, GW_OWNER) : nullptr;
    if (!IsPowerUserMenuOwner(owner)) return;
    const UINT message = PowerMenuAccessMessage();
    if (!message) return;
    // Copy only handles/IDs. The event may come from another Explorer thread;
    // shared mapping access and cloak changes stay on the taskbar owner thread.
    std::vector<std::pair<HWND, DWORD>> targets;
    { std::lock_guard lock(windowsMutex);
      for (const auto& [window, state] : windows)
          if (state->primary) targets.emplace_back(window, state->ownerId); }
    for (const auto& [window, host] : targets)
    {
        DWORD_PTR accepted = 0;
        SendMessageTimeoutW(window, message, host, reinterpret_cast<LPARAM>(owner),
            SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 100, &accepted);
    }
}
catch (...) {}

LRESULT CALLBACK Subclass(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) try
{
    const auto state = Find(window);
    if (!state) return DefSubclassProc(window, message, wParam, lParam);
    if (message == WM_NCDESTROY)
    {
        Detach(window, state, true);
        return DefSubclassProc(window, message, wParam, lParam);
    }
    if (message == WM_DISPLAYCHANGE || message == WM_DPICHANGED ||
        (message == WM_POWERBROADCAST && (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)))
    {
        state->nextOwnerCheck = 0;
        state->verifyCloak = true;
        if (state->primary && state->ownsAutoHide)
            state->displayRecovery.Schedule(GetTickCount64());
    }
    // These are explicit taskbar keyboard/mouse operations, not passive
    // WM_ACTIVATE/WM_SETFOCUS caused by another application minimizing.
    const bool powerUserMenu = IsPowerUserMenuHotkey(message, lParam);
    if (powerUserMenu) ArmContextMenu(window, state);
    const bool explicitReveal = powerUserMenu || message == WM_MOUSEACTIVATE ||
        (message == WM_HOTKEY && (wParam == 0x1fe || wParam == 0x1ff || wParam == 0x24e)) ||
        (message == WM_SYSCOMMAND && (wParam & 0xfff0) == SC_TASKLIST) ||
        ((message == 0x55c || message == 0x55d) && wParam != 0);
    if (explicitReveal)
    {
        if (const auto snapshot = ReadNativeSnapshot(state->mapping);
            snapshot && snapshot->ownerProcessId == state->ownerId)
        {
            InterlockedExchange(&state->mapping->minimizeCancelled, snapshot->minimizeSequence);
            { std::lock_guard lock(state->mutex); state->startMenu.Reveal(GetTickCount64()); }
            // Other taskbars may belong to different UI threads. Cancel their
            // matching request too without synchronous cross-thread recursion.
            std::lock_guard lock(windowsMutex);
            for (const auto& [other, otherState] : windows)
                if (other != window && otherState->mapping == state->mapping)
                    PostMessageW(other, RegisterWindowMessageW(kApplyMessageName), 0, 0);
        }
        Update(window, state, false);
    }
    const bool powerMenuAccess = PowerMenuAccessMessage() != 0 && message == PowerMenuAccessMessage();
    if (message == RegisterWindowMessageW(kBeginMenuAccess) || powerMenuAccess)
    {
        const HWND powerMenuOwner = powerMenuAccess ? reinterpret_cast<HWND>(lParam) : nullptr;
        if (state->detaching || wParam != state->ownerId || !lParam ||
            (powerMenuAccess && !IsPowerUserMenuOwner(powerMenuOwner)) ||
            WaitForSingleObject(state->owner, 0) != WAIT_TIMEOUT) return 0;
        if (const auto snapshot = ReadNativeSnapshot(state->mapping);
            !snapshot || !snapshot->enabled || snapshot->ownerProcessId != state->ownerId) return 0;
        ArmContextMenu(window, state);
        { std::lock_guard lock(state->mutex);
          if (powerMenuAccess)
          {
              const DWORD thread = GetWindowThreadProcessId(powerMenuOwner, nullptr);
              GUITHREADINFO info{};
              if (ReadMenu(thread, info)) state->contextMenuThread = thread;
          }
          else state->externalMenuToken = static_cast<DWORD>(lParam); }
        // UIA does not send a mouse/WM_CONTEXTMENU gesture. Uncloak its owner
        // synchronously before the XAML provider creates an owned popup.
        if (!Update(window, state, false)) return 0;
        DWORD cloak = 0;
        return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak))) &&
            !(cloak & DWM_CLOAKED_APP);
    }
    if (message == RegisterWindowMessageW(kCancelMenuAccess))
    {
        {
            std::lock_guard lock(state->mutex);
            if (wParam != state->ownerId || !lParam ||
                state->externalMenuToken != static_cast<DWORD>(lParam)) return 0;
            state->externalMenuToken = 0;
            if (!state->contextMenuPopup && !state->contextMenuThread)
                state->contextMenuUntil = 0;
        }
        Update(window, state, false);
        return 1;
    }
    const UINT apply = RegisterWindowMessageW(kApplyMessageName);
    if (message == apply)
    {
        state->verifyCloak = true;
        if (wParam == state->ownerId && lParam == kStartMenuBeginCommand)
        { std::lock_guard lock(state->mutex); state->startMenu.Reset(); }
        const bool updated = Update(window, state, false);
        DefSubclassProc(window, message, wParam, lParam);
        return updated && state->mapping->suppressionStatus >= kStatusIdle
            ? kMinimizeApplyAcknowledged : 0;
    }
    if (message == WM_TIMER && wParam == kTimer)
    { Update(window, state, false); return 0; }
    if (message == WM_ENTERMENULOOP || message == WM_CONTEXTMENU)
    {
        ArmContextMenu(window, state);
        { std::lock_guard lock(state->mutex);
          if (message == WM_ENTERMENULOOP) state->menuLoop = true; }
        // Release the owner before Explorer creates its menu; a later host
        // visibility scan can cloak the menu along with the taskbar on Win10.
        Update(window, state, false);
    }
    if (message == WM_WINDOWPOSCHANGING && lParam)
        HoldClassicMenuPosition(window, state, *reinterpret_cast<WINDOWPOS*>(lParam));
    const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
    if (message == WM_EXITMENULOOP)
    {
        { std::lock_guard lock(state->mutex);
          state->menuLoop = false; state->contextMenuUntil = 0; state->contextMenuThread = 0;
          state->contextMenuPopup = nullptr; state->previousPopups.clear(); }
        Update(window, state, false);
    }
    else if (message == WM_WINDOWPOSCHANGED || message == WM_SHOWWINDOW)
        Update(window, state, false);
    else if (message == WM_SIZE || message == WM_DPICHANGED || message == WM_THEMECHANGED || message == WM_SETTINGCHANGE || message == WM_DWMCOMPOSITIONCHANGED)
        Update(window, state, true);
    return result;
}
catch (...)
{
    if (auto state = Find(window))
    {
        InterlockedExchange(&state->mapping->status, kStatusFailed);
        InterlockedExchange(&state->mapping->suppressionStatus, kStatusFailed);
        Detach(window, state);
    }
    return DefSubclassProc(window, message, wParam, lParam);
}
}

bool IsClassicTaskbarPlatform() noexcept
{
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto getVersion = reinterpret_cast<RtlGetVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version{sizeof(version)};
    return getVersion && getVersion(&version) == 0 && version.dwMajorVersion == 10 && version.dwBuildNumber < 22000;
}

bool Retire(HWND window) noexcept try
{
    if (auto state = Find(window)) return Detach(window, state);
    // A prior stop may have restored windows but failed to patch one entry.
    // Retry that stop before acknowledging the replacement instance.
    std::lock_guard lock(windowsMutex);
    return !windows.empty() || StopHooks();
}
catch (...) { return false; }

void ObserveTaskbarInput(HWND source, DWORD messageTime) noexcept try
{
    if (!source || !messageTime || hookInstanceRetired.load()) return;
    std::vector<std::pair<HWND, std::shared_ptr<WindowState>>> targets;
    { std::lock_guard lock(windowsMutex);
      for (const auto& entry : windows) targets.push_back(entry); }
    for (const auto& [window, state] : targets)
    {
        if (!IsTrayOrigin(source, window) || WaitForSingleObject(state->owner, 0) != WAIT_TIMEOUT) continue;
        const auto snapshot = ReadNativeSnapshot(state->mapping);
        if (!snapshot || !snapshot->enabled || snapshot->ownerProcessId != state->ownerId) continue;
        SetPropW(window, kMinimizeInputTickProperty, ULongToHandle(messageTime));
        InterlockedExchange(&state->mapping->minimizeCancelled, snapshot->minimizeSequence);
        // All taskbar threads release the current request before a subsequent
        // application minimize can be mistaken for a passive activation.
        for (const auto& [other, otherState] : targets)
            if (otherState->mapping == state->mapping)
                PostMessageW(other, RegisterWindowMessageW(kApplyMessageName), 0, 0);
    }
}
catch (...) {}

void ObserveMenuMessage(HWND source, UINT message) noexcept try
{
    if (message != WM_ENTERMENULOOP && message != WM_EXITMENULOOP && message != WM_CONTEXTMENU)
        return;
    std::vector<std::pair<HWND, std::shared_ptr<WindowState>>> targets;
    { std::lock_guard lock(windowsMutex);
      for (const auto& entry : windows) targets.push_back(entry); }
    for (const auto& [window, state] : targets)
        if (IsTrayOrigin(source, window))
        {
            if (message != WM_EXITMENULOOP) ArmContextMenu(window, state);
            { std::lock_guard lock(state->mutex);
              if (message != WM_CONTEXTMENU) state->menuLoop = message == WM_ENTERMENULOOP;
              state->contextMenuThread = 0;
              state->contextMenuPopup = nullptr;
              state->contextMenuUntil = message == WM_EXITMENULOOP ? 0 : GetTickCount64() + 1500; }
            if (GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId())
                Update(window, state, false);
            else
                PostMessageW(window, RegisterWindowMessageW(kApplyMessageName), 0, 0);
        }
}
catch (...) {}

bool Attach(HWND window, SharedState* mapping, bool classic, AppBarMessage appBarMessage,
    CursorPosition cursorPosition, CloakWriter cloakWriter) try
{
    if (auto existing = Find(window)) return Update(window, existing, false);
    DWORD process = 0;
    if (GetWindowThreadProcessId(window, &process) != GetCurrentThreadId() || process != GetCurrentProcessId()) return false;
    wchar_t name[64]{};
    GetClassNameW(window, name, 64);
    if (wcscmp(name, L"Shell_TrayWnd") != 0 && wcscmp(name, L"Shell_SecondaryTrayWnd") != 0) return false;
    const auto snapshot = ReadNativeSnapshot(mapping);
    if (!snapshot || !snapshot->enabled ||
        (!classic && !snapshot->suppressTaskbar && mapping->autoHideRestore < 0 &&
            !HasMinimizeProtection(*snapshot))) return false;
    auto state = std::make_shared<WindowState>();
    state->mapping = mapping; state->classic = classic; state->ownerId = snapshot->ownerProcessId;
    state->primary = wcscmp(name, L"Shell_TrayWnd") == 0;
    state->appBarMessage = appBarMessage;
    state->cursorPosition = cursorPosition ? cursorPosition : &GetCursorPos;
    state->cloakWriter = cloakWriter;
    state->owner = OpenProcess(SYNCHRONIZE, FALSE, state->ownerId);
    if (!state->owner || WaitForSingleObject(state->owner, 0) != WAIT_TIMEOUT) return false;
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&Attach), &pinned)) return false;
    if (!SetWindowSubclass(window, Subclass, kSubclass, 0)) return false;
    bool installed;
    {
        // Match the last-window stop's lock order: no attachment can enable
        // hooks just before the previous last window disables them again.
        std::lock_guard lock(windowsMutex);
        installed = InstallHooks(classic);
        if (installed) windows.emplace(window, state);
    }
    if (!installed)
    {
        RemoveWindowSubclass(window, Subclass, kSubclass);
        return false;
    }
    state->menuMouseHook = SetWindowsHookExW(WH_MOUSE, MenuMouseProc, nullptr, GetCurrentThreadId());
    state->menuMessageHook = SetWindowsHookExW(WH_CALLWNDPROC, MenuMessageProc, nullptr, GetCurrentThreadId());
    state->inputMessageHook = SetWindowsHookExW(WH_GETMESSAGE, InputMessageProc, nullptr, GetCurrentThreadId());
    if (state->primary)
    {
        state->powerMenuEventHook = SetWinEventHook(EVENT_SYSTEM_MENUSTART,
            EVENT_SYSTEM_MENUPOPUPSTART, pinned, PowerMenuEventProc,
            GetCurrentProcessId(), 0, WINEVENT_INCONTEXT);
    }
    if (!state->menuMouseHook || !state->menuMessageHook || !state->inputMessageHook ||
        (state->primary && !state->powerMenuEventHook) ||
        !SetPropW(window, kHookOwnerProperty, pinned) ||
        !SetPropW(window, kAttachedProperty, reinterpret_cast<HANDLE>(1)) ||
        !SetTimer(window, kTimer, 250, nullptr))
    { Detach(window, state); return false; }
    return Update(window, state, true);
}
catch (...)
{
    if (auto state = Find(window)) Detach(window, state);
    return false;
}
}
