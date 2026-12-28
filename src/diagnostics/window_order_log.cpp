#include "diagnostics/window_order_log.h"
#include "diagnostics/diagnostic_log.h"
#include "common/constants.h"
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

const wchar_t* Surface(HWND window)
{
    wchar_t name[64]{};
    if (!GetClassNameW(window, name, 64)) return nullptr;
    if (!wcscmp(name, kFloatingDockWindowClassName)) return L"dock";
    if (!wcscmp(name, kFloatingPopupWindowClassName)) return L"popup";
    if (!wcscmp(name, kQuickNavigationWindowClassName)) return L"navigation";
    if (!wcscmp(name, L"SnowDesktop.StatusBar")) return L"bar";
    if (!wcscmp(name, L"SnowDesktop.NativeSystemPanel")) return L"panel";
    if (!wcscmp(name, L"SnowDesktop.ModernMenuPopup")) return L"menu";
    return nullptr;
}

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
    int subjectIndex = -1;
    int backdropIndex = -1;
    int anchorIndex = -1;
};

Overlap FindOverlap(HWND target, const RECT& frame, HWND subject, HWND backdrop = nullptr, HWND anchor = nullptr)
{
    Overlap result;
    HWND window = GetTopWindow(nullptr);
    for (unsigned i = 0; window && i < kMaxWindows; ++i, window = GetWindow(window, GW_HWNDNEXT))
    {
        if (window == target) result.targetIndex = static_cast<int>(i);
        if (window == subject) result.subjectIndex = static_cast<int>(i);
        if (window == backdrop) result.backdropIndex = static_cast<int>(i);
        if (window == anchor) result.anchorIndex = static_cast<int>(i);
        if ((!target || result.targetIndex >= 0) && (!subject || result.subjectIndex >= 0) &&
            (!backdrop || result.backdropIndex >= 0) && (!anchor || result.anchorIndex >= 0)) break;
        if (!target || result.targetIndex >= 0 || IsRectEmpty(&frame) || !IsWindowVisible(window)) continue;
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        HWND& candidate = (style & WS_EX_TOPMOST) ? result.topmost : result.ordinary;
        if (candidate || (style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) ||
            fullscreen::IsShellWindow(window)) continue;
        RECT other{}, overlap{};
        if (VisibleFrame(window, other) && IntersectRect(&overlap, &frame, &other))
            candidate = window;
    }
    // A missing target makes all potential blockers inconclusive.
    if (result.targetIndex < 0) result.ordinary = result.topmost = nullptr;
    return result;
}

void Schedule(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time,
    const wchar_t* event, ULONGLONG* next = nullptr)
{
    const auto target = wire::Capture(window);
    if (!target.thread || target.process == GetCurrentProcessId() || fullscreen::IsShellWindow(window)) return;
    if (next)
    {
        const auto now = GetTickCount64();
        if (now < *next) return;
        *next = now + 100;
    }
    const DWORD received = GetTickCount();
    const HWND initial = GetForegroundWindow();
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    const HWND registered = bar ? bar->RegisteredAppBarWindow(monitor) : nullptr;
    const HWND surface = bar && !registered ? bar->InteractionWindow(monitor) : registered;
    // The first reserved-layer check runs after 100 ms. Preserve the order
    // on receipt even if that check restores it before the delayed sample.
    RECT initialFrame{};
    const auto first = VisibleFrame(window, initialFrame)
        ? FindOverlap(window, initialFrame, surface) : Overlap{};
    // Let the normal foreground/placement handlers run. Keep no references
    // to the status bar, which may be rebuilt while the sample is pending.
    const auto sample = [=](bool followup) {
        if (!IsLogEnabled(DiagnosticLogModule::System) || !wire::Current(target)) return false;
        const HWND foreground = GetForegroundWindow();
        RECT frame{};
        const bool visible = VisibleFrame(window, frame);
        const auto above = visible ? FindOverlap(window, frame, IsWindow(surface) ? surface : nullptr) : Overlap{};
        if (!wire::Current(target)) return false;
        const HWND owner = above.ordinary ? GetAncestor(window, GA_ROOTOWNER) : nullptr;
        const bool related = owner && owner == GetAncestor(above.ordinary, GA_ROOTOWNER);
        const bool stable = foreground == GetForegroundWindow();
        const wchar_t* result = !stable ? L"changing" :
            foreground != window ? L"other-foreground" :
            !visible || above.targetIndex < 0 ? L"unknown" :
            related ? L"foreground-with-owned-overlap" :
            above.ordinary ? L"foreground-with-ordinary-overlap" :
            above.topmost ? L"foreground-with-topmost-overlap" : L"foreground";
        wchar_t message[1152]{};
        swprintf_s(message, L"[WindowOrder] event=%ls ageMs=%lu received=%lu followup=%d initialFg=%p initialZ=%d "
            L"initialOrdinaryAbove=%p initialTopmostAbove=%p fg=%p fgStable=%d result=%ls "
            L"bar=%p registered=%d barZ=%d/%d barTop=%d target=%ls visible=%d z=%d ordinaryAbove=%ls topmostAbove=%ls",
            event, time ? GetTickCount() - time : 0UL,
            received, followup, initial, first.targetIndex, first.ordinary, first.topmost,
            foreground, stable, result, surface, registered != nullptr,
            first.subjectIndex, above.subjectIndex, Topmost(surface), Description(window).text, visible, above.targetIndex,
            Description(above.ordinary).text, Description(above.topmost).text);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
        return stable && foreground == window && above.ordinary && !related;
    };
    scheduler.ScheduleOnce(160, [sample, &scheduler](UiScheduleToken) {
        // One more observation beyond the reserved-layer retry (100 + 240 ms).
        if (sample(false))
            scheduler.ScheduleOnce(260, [sample](UiScheduleToken) { sample(true); });
    });
}
}

LayerChange::Sample LayerChange::Capture() const noexcept
{
    Sample sample;
    sample.foreground = GetForegroundWindow();
    RECT frame{};
    if (!VisibleFrame(sample.foreground, frame)) frame = {};
    const auto order = FindOverlap(sample.foreground, frame, subject_, backdrop_, anchor_);
    sample.foregroundZ = order.targetIndex;
    sample.subjectZ = order.subjectIndex;
    sample.backdropZ = order.backdropIndex;
    sample.anchorZ = order.anchorIndex;
    sample.ordinary = order.ordinary;
    sample.topmost = order.topmost;
    sample.subjectTop = Topmost(subject_);
    sample.backdropTop = Topmost(backdrop_);
    sample.stable = sample.foreground == GetForegroundWindow();
    return sample;
}

LayerChange::LayerChange(const wchar_t* operation, HWND subject, HWND anchor, HWND backdrop) noexcept
    : subject_(subject), anchor_(anchor), backdrop_(backdrop)
{
    if (!IsLogEnabled(DiagnosticLogModule::System) || !subject) return;
    const DWORD error = GetLastError();
    surface_ = Surface(subject);
    if (surface_)
    {
        if (anchor == HWND_TOPMOST || anchor == HWND_NOTOPMOST || anchor == HWND_BOTTOM) anchor_ = nullptr;
        started_ = GetTickCount();
        operation_ = operation;
        before_ = Capture();
    }
    SetLastError(error);
}

LayerChange::~LayerChange() noexcept
{
    if (!operation_ || !IsLogEnabled(DiagnosticLogModule::System)) return;
    const DWORD error = GetLastError();
    const Sample after = Capture();
    // Keep actual changes. Repeated policy requests with the same result
    // should not crowd a failure out of the rotating log.
    static thread_local HWND lastSubject = nullptr, lastAnchor = nullptr, lastBackdrop = nullptr;
    static thread_local const wchar_t* lastOperation = nullptr;
    static thread_local Sample lastSample;
    static thread_local DWORD lastTick = 0;
    if (before_ == after)
    {
        if (subject_ == lastSubject && anchor_ == lastAnchor && backdrop_ == lastBackdrop &&
            lastOperation == operation_ && after == lastSample && started_ - lastTick < 1000)
        {
            SetLastError(error);
            return;
        }
        lastSubject = subject_;
        lastAnchor = anchor_;
        lastBackdrop = backdrop_;
        lastOperation = operation_;
        lastSample = after;
        lastTick = started_;
    }
    else lastSubject = nullptr;
    wchar_t message[768]{};
    swprintf_s(message, L"[WindowOrder] event=layer surface=%ls action=%ls tick=%lu elapsedMs=%lu "
        L"window=%p z=%d/%d top=%d/%d backdrop=%p bgZ=%d/%d bgTop=%d/%d anchor=%p anchorZ=%d/%d "
        L"fg=%p/%p fgZ=%d/%d fgStable=%d/%d ordinaryAboveFg=%p/%p topmostAboveFg=%p/%p",
        surface_, operation_, started_, GetTickCount() - started_,
        subject_, before_.subjectZ, after.subjectZ, before_.subjectTop, after.subjectTop,
        backdrop_, before_.backdropZ, after.backdropZ, before_.backdropTop, after.backdropTop,
        anchor_, before_.anchorZ, after.anchorZ, before_.foreground, after.foreground,
        before_.foregroundZ, after.foregroundZ, before_.stable, after.stable,
        before_.ordinary, after.ordinary, before_.topmost, after.topmost);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
    SetLastError(error);
}

void ObservePress(UiAnimationScheduler& scheduler, const StatusBar* bar, POINT point, DWORD time)
{
    static thread_local ULONGLONG next = 0;
    if (!IsLogEnabled(DiagnosticLogModule::System)) return;
    Schedule(scheduler, bar, GetAncestor(WindowFromPoint(point), GA_ROOT), time, L"press", &next);
}

void ObserveForeground(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time)
{
    static thread_local ULONGLONG next = 0;
    if (IsLogEnabled(DiagnosticLogModule::System))
        Schedule(scheduler, bar, window, time, L"foreground", &next);
}

void ObserveDockActivation(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, bool restoring)
{
    if (IsLogEnabled(DiagnosticLogModule::System))
        Schedule(scheduler, bar, window, GetTickCount(), restoring ? L"dock-restore" : L"dock-activate");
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
