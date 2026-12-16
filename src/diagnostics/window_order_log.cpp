#include "diagnostics/window_order_log.h"
#include "diagnostics/diagnostic_log.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_window_source_cloak.h"
#include "platform/foreground_fullscreen.h"
#include "platform/window_support/window_support_protocol.h"
#include "system/status_bar/status_bar.h"
#include "ui/menu/modern_menu.h"
#include "ui/render/ui_animation_scheduler.h"

#include <cwchar>
#include <dwmapi.h>

namespace snowdesktop::diagnostics::window_order
{
namespace
{
namespace wire = window_support::protocol;
constexpr unsigned kMaxWindows = 512;

bool VisibleFrame(HWND window, RECT& frame)
{
    if (!window || !IsWindowVisible(window) || IsIconic(window)) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
        !GetWindowRect(window, &frame)) return false;
    return !IsRectEmpty(&frame);
}

bool Topmost(HWND window)
{
    return window && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST);
}

// Report only window metadata. In particular, a native TOPMOST style alone
// does not say that SnowDesktop requested a pin.
struct Description
{
    wchar_t text[192] = L"-";

    explicit Description(HWND window)
    {
        if (!window) return;
        const HWND border = static_cast<HWND>(GetPropW(window, L"SnowDesktop.DockWindowPin"));
        wchar_t name[64]{};
        const bool pin = border && GetClassNameW(border, name, 64) &&
            wcscmp(name, L"SnowDesktopDockWindowPinBorder") == 0;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        swprintf_s(text, L"%p(pid=%lu owner=%p top=%d pin=%d minTarget=%d cloakOwner=%d)",
            window, pid, GetWindow(window, GW_OWNER), Topmost(window), pin,
            IsWindow(static_cast<HWND>(GetPropW(window, dock_minimize::kTargetProperty))),
            IsWindow(static_cast<HWND>(GetPropW(window, dock_source_cloak::OwnerProperty))));
    }
};

struct Overlap
{
    HWND ordinary = nullptr;
    HWND topmost = nullptr;
    int targetIndex = -1;
    int barIndex = -1;
};

Overlap FindOverlap(HWND target, const RECT& frame, HWND bar)
{
    Overlap result;
    HWND window = GetTopWindow(nullptr);
    for (unsigned i = 0; window && i < kMaxWindows; ++i, window = GetWindow(window, GW_HWNDNEXT))
    {
        if (window == target)
        {
            result.targetIndex = static_cast<int>(i);
            return result;
        }
        if (window == bar) result.barIndex = static_cast<int>(i);
        if (!IsWindowVisible(window)) continue;
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        HWND& candidate = (style & WS_EX_TOPMOST) ? result.topmost : result.ordinary;
        if (candidate || (style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) ||
            fullscreen::IsShellWindow(window)) continue;
        RECT other{}, overlap{};
        if (VisibleFrame(window, other) && IntersectRect(&overlap, &frame, &other))
            candidate = window;
    }
    // The target disappeared or was beyond the scan limit. No ordering proof.
    return {};
}

void Schedule(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time, bool press)
{
    const auto target = wire::Capture(window);
    if (!target.thread || target.process == GetCurrentProcessId() || fullscreen::IsShellWindow(window)) return;
    // Bound bursts independently: an activation must not suppress the click
    // that prompted it, and a failed activation may produce only a click.
    static thread_local ULONGLONG nextPress = 0, nextForeground = 0;
    auto& next = press ? nextPress : nextForeground;
    const auto now = GetTickCount64();
    if (now < next) return;
    next = now + 100;

    const HWND initial = GetForegroundWindow();
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    const HWND registered = bar ? bar->RegisteredAppBarWindow(monitor) : nullptr;
    const HWND surface = bar && !registered ? bar->InteractionWindow(monitor) : registered;
    // Let the normal foreground/placement handlers run. Keep no references
    // to the status bar, which may be rebuilt while the sample is pending.
    scheduler.ScheduleOnce(160, [=](UiScheduleToken) {
        if (!IsLogEnabled(DiagnosticLogModule::System) || !wire::Current(target)) return;
        const HWND foreground = GetForegroundWindow();
        RECT frame{};
        const bool visible = VisibleFrame(window, frame);
        const auto above = visible ? FindOverlap(window, frame, surface) : Overlap{};
        if (!wire::Current(target)) return;
        wchar_t message[1024]{};
        swprintf_s(message, L"[WindowOrder] event=%ls ageMs=%lu initialFg=%p fg=%p fgStable=%d "
            L"bar=%p registered=%d barAboveZ=%d barTop=%d target=%ls visible=%d z=%d ordinaryAbove=%ls topmostAbove=%ls",
            press ? L"press" : L"foreground", time ? GetTickCount() - time : 0UL,
            initial, foreground, foreground == GetForegroundWindow(), surface, registered != nullptr,
            above.barIndex, Topmost(surface), Description(window).text, visible, above.targetIndex,
            Description(above.ordinary).text, Description(above.topmost).text);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
    });
}
}

void ObservePress(UiAnimationScheduler& scheduler, const StatusBar* bar, POINT point, DWORD time)
{
    if (!IsLogEnabled(DiagnosticLogModule::System)) return;
    Schedule(scheduler, bar, GetAncestor(WindowFromPoint(point), GA_ROOT), time, true);
}

void ObserveForeground(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time)
{
    if (IsLogEnabled(DiagnosticLogModule::System))
        Schedule(scheduler, bar, window, time, false);
}

namespace
{
void RecordTrayMenu(HWND panel, HWND menu, DWORD age)
{
    if (!IsLogEnabled(DiagnosticLogModule::System) || !menu ||
        GetWindowThreadProcessId(panel, nullptr) != GetCurrentThreadId() ||
        GetWindowThreadProcessId(menu, nullptr) != GetCurrentThreadId()) return;
    RECT panelFrame{}, menuFrame{}, overlap{};
    if (!VisibleFrame(panel, panelFrame) || !VisibleFrame(menu, menuFrame)) return;
    const bool intersects = IntersectRect(&overlap, &panelFrame, &menuFrame) != FALSE;
    int panelIndex = -1, menuIndex = -1;
    HWND window = GetTopWindow(nullptr);
    for (unsigned i = 0; window && i < kMaxWindows; ++i, window = GetWindow(window, GW_HWNDNEXT))
    {
        if (window == panel) panelIndex = static_cast<int>(i);
        if (window == menu) menuIndex = static_cast<int>(i);
        if (panelIndex >= 0 && menuIndex >= 0) break;
    }
    const wchar_t* order = !intersects ? L"NO_OVERLAP" :
        panelIndex < 0 || menuIndex < 0 ? L"UNKNOWN" :
        panelIndex < menuIndex ? L"PANEL_ABOVE_MENU" : L"MENU_ABOVE_PANEL";
    wchar_t message[320]{};
    swprintf_s(message, L"[WindowOrder] event=tray ageMs=%lu order=%ls fg=%p "
        L"panel=%p z=%d top=%d menu=%p z=%d top=%d owner=%p",
        age, order, GetForegroundWindow(), panel, panelIndex, Topmost(panel),
        menu, menuIndex, Topmost(menu), GetWindow(menu, GW_OWNER));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
}
}

void ObserveTrayMenu(modern_menu::EventPump& pump, HWND panel)
{
    if (!pump.dispatchScheduledWork || !IsLogEnabled(DiagnosticLogModule::System)) return;
    wchar_t name[64]{};
    if (!GetClassNameW(panel, name, 64) || wcscmp(name, L"SnowDesktop.NativeSystemPanel") != 0) return;
    // Only the current menu's pump owns this callback. Dismissal cannot leave
    // an outstanding timer that samples a later, unrelated menu.
    pump.dispatchScheduledWork = [run = pump.dispatchScheduledWork, panel, started = GetTickCount(),
                                  root = HWND{}, samples = 0]() mutable {
        run();
        if (samples == 2 || !IsLogEnabled(DiagnosticLogModule::System)) return;
        const HWND active = modern_menu::ActiveRootWindow();
        if (!root) root = active;
        const DWORD age = GetTickCount() - started;
        if (!active || active != root || age < (samples ? 450u : 80u)) return;
        ++samples;
        RecordTrayMenu(panel, root, age);
    };
}
}
