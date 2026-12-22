#pragma once

#include "app/popup/popup_window_pair_z_order.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "diagnostics/diagnostic_log.h"
#include "platform/window_observation.h"
#include <cwchar>
#include <utility>

namespace snowdesktop::reserved_layer
{
using window_observation::InspectReservedLayer;
using window_observation::LayerIssue;
using window_observation::ReservedLayerOrder;
using window_observation::ReservedLayerPass;
enum class Surface { Bar, Dock };

// A merged strip promotes its icon window first and anchors the bar to it.
// Only the leading window of a strip may choose an external insertion point.
bool PlaceTopmost(HWND content, DesktopBackdropCompositor* backdrop, bool restack = false);
bool PreserveExternalOverlays(HWND content, DesktopBackdropCompositor* backdrop, HWND dock);

// The helper is the only HWND that needs moving when a popup splits a pair.
// Recheck before deciding whether the content itself also needs attention.
inline ReservedLayerOrder RepairBackdrop(HMONITOR monitor, HWND content,
    DesktopBackdropCompositor& backdrop, HWND dock, ReservedLayerOrder order)
{
    if (order.issue != LayerIssue::Backdrop) return order;
    const HWND helper = backdrop.PopupBackdropWindow();
    if (!helper || GetWindowThreadProcessId(helper, nullptr) != GetCurrentThreadId() ||
        GetWindowThreadProcessId(content, nullptr) != GetCurrentThreadId())
        return {LayerIssue::Unavailable};
    const diagnostics::window_order::LayerChange trace(L"reattach", content, dock, helper);
    if (!popup_window_pair_z_order::IsTopmost(helper))
        backdrop.SetPopupTopmost(true);
    backdrop.Reattach(content);
    return InspectReservedLayer(monitor, content, backdrop.PopupBackdropWindow(), dock);
}

// One instance per native bar/Dock. Destroying the host also revokes its retry.
class Repair
{
    struct Failure
    {
        std::uint64_t token = 0;
        HMONITOR monitor = nullptr;
        HWND content = nullptr, helper = nullptr, dock = nullptr;
        DWORD thread = 0;
        ReservedLayerOrder order{};
        DWORD obstructionThread = 0;
        DWORD obstructionProcess = 0;
        bool operator==(const Failure&) const = default;
    };
    Failure pending_;

public:
    void Reset() noexcept { pending_ = {}; }

    template<class Fullscreen>
    bool Run(Surface surface, ReservedLayerPass pass, HMONITOR monitor, HWND content,
        DesktopBackdropCompositor& backdrop, HWND dock, bool& restackPending, Fullscreen&& fullscreen)
    {
        const Failure previous = std::exchange(pending_, Failure{});
        const DWORD thread = GetCurrentThreadId();
        const HWND helper = backdrop.PopupBackdropWindow();
        // The merged Dock is a positioning target here, not just an anchor.
        const auto current = [&] {
            return content && GetWindowThreadProcessId(content, nullptr) == thread &&
                (!helper || GetWindowThreadProcessId(helper, nullptr) == thread) &&
                (!dock || GetWindowThreadProcessId(dock, nullptr) == thread) &&
                backdrop.PopupBackdropWindow() == helper;
        };
        if (!current()) return false;
        auto order = InspectReservedLayer(monitor, content, helper, dock);
        if (order.issue == LayerIssue::None)
            return PreserveExternalOverlays(content, &backdrop, dock);
        if (fullscreen()) return true;
        if (!current()) return false;
        const auto initial = order;
        order = RepairBackdrop(monitor, content, backdrop, dock, order);
        if (order.issue == LayerIssue::None)
        {
            restackPending = false;
            return PreserveExternalOverlays(content, &backdrop, dock);
        }
        if (order.issue == LayerIssue::Backdrop || order.issue == LayerIssue::Unavailable ||
            order.issue == LayerIssue::Unknown || !current()) return false;

        // A preview/menu check has no token. It may confirm the same failure
        // but cannot authorize a demotion or start a new retry on its own.
        Failure failure{pass.token ? pass.token : previous.token, monitor, content, helper, dock, thread, order};
        if (order.obstruction)
        {
            failure.obstructionThread = GetWindowThreadProcessId(order.obstruction, &failure.obstructionProcess);
            if (!failure.obstructionThread || !failure.obstructionProcess) return false;
        }
        const bool reenter = pass.retry && pass.token && order.issue == LayerIssue::OrdinaryAbove &&
            initial == order && previous == failure &&
            InspectReservedLayer(monitor, content, helper, dock) == order;
        if (reenter)
        {
            if (dock) popup_window_pair_z_order::Apply(
                dock, nullptr, HWND_NOTOPMOST, false, POINT{}, SIZE{});
            if (current()) backdrop.SetPopupWindowPairZOrder(content, HWND_NOTOPMOST, false);
        }
        // Always finish a demotion by restoring the surviving host, including
        // when an intermediate SetWindowPos failed or dispatched callbacks.
        const bool dockPlaced = !dock || (GetWindowThreadProcessId(dock, nullptr) == thread &&
            PlaceTopmost(dock, nullptr, true));
        if (!current())
        {
            if (reenter && GetWindowThreadProcessId(content, nullptr) == thread &&
                IsWindowVisible(content) && !popup_window_pair_z_order::IsTopmost(content))
                PlaceTopmost(content, nullptr, true);
            return false;
        }
        const bool contentPlaced = dock ? backdrop.SetPopupWindowPairZOrder(content, dock, true)
                                        : PlaceTopmost(content, &backdrop, true);
        if (!current()) return false;
        const auto after = InspectReservedLayer(monitor, content, helper, dock);
        const bool restored = dockPlaced && contentPlaced && after.issue == LayerIssue::None;
        if (after.issue == LayerIssue::OrdinaryAbove && after == order && !pass.retry &&
            (pass.token || (previous.token && initial == order && previous == failure)))
            pending_ = failure;
        if (diagnostics::IsLogEnabled(DiagnosticLogModule::System))
        {
            wchar_t message[288]{};
            swprintf_s(message, L"[WindowOrder] event=%ls monitor=%p bar=%p dock=%p retry=%d restored=%d "
                L"pass=%llu reenter=%d obstruction=%p",
                surface == Surface::Bar ? L"bar-restack" : L"dock-restack", monitor,
                surface == Surface::Bar ? content : nullptr, surface == Surface::Bar ? dock : content,
                pass.retry, restored, pass.token, reenter, order.obstruction);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
        }
        if (restored) restackPending = false;
        return restored;
    }
};
}
