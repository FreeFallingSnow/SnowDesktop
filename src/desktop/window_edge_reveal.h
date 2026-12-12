#pragma once

#include <span>

#include "ui/render/ui_animation_scheduler.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct ID2D1Device;
struct IDCompositionDesktopDevice;
class DockWindowTransition;

namespace snowdesktop
{
namespace window_support::protocol { struct WindowIdentity; }

class WindowEdgeReveal
{
public:
    using OcclusionProvider = std::function<std::vector<RECT>(const RECT&)>;
    using DiagnosticCallback = std::function<void(const wchar_t*)>;
    struct DockAnimationTarget { RECT anchor; int effect; int position; };
    using DockAnimationProvider = std::function<std::optional<DockAnimationTarget>(HWND)>;
    using WindowEligibility = std::function<bool(HWND)>;
    inline static constexpr wchar_t DockBoundaryProperty[] = L"SnowDesktop.Dock.ShowDesktopDockBoundary";
    inline static constexpr wchar_t DockDeferredStackProperty[] = L"SnowDesktop.Dock.ShowDesktopDeferredStack";

    WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
        OcclusionProvider occlusions, DiagnosticCallback diagnostics, DockAnimationProvider dockAnimation,
        WindowEligibility eligible);
    ~WindowEdgeReveal();

    enum class Phase { BeforeMinimize, BeforeRestore };
    bool Start(HWND window, Phase phase, DWORD deadline, DWORD showDesktopAction,
        ID2D1Device* d2d, IDCompositionDesktopDevice* composition, bool slideToEdge = true,
        LARGE_INTEGER groupBegin = {});
    bool StartShellMinimizeBatch(DWORD deadline, DWORD action, bool slideToEdge, ID2D1Device* d2d,
        IDCompositionDesktopDevice* composition, LARGE_INTEGER groupBegin = {}, HWND dockBoundary = nullptr,
        bool deferDockStack = false);
    bool StartShellRestoreBatch(DWORD deadline, DWORD action);
    bool AlignOutgoingDockStack(DWORD deadline, DWORD action, DWORD peerProcess = 0) const;
    void CancelMinimize(HWND window, DWORD deadline);
    bool ObserveWindow(HWND window, DWORD event);
    bool RecordSystemMinimize(HWND window, DWORD showDesktopAction);
    bool ClearPendingRestore(DWORD showDesktopAction);
    bool HasPendingRestore(HWND window, std::span<const HWND> related = {}) const;
    bool HasRestorableWindows() const;
    bool CanToggleFromWallpaper() const;
    void Reset();
    bool IsAnimating() const noexcept;

private:
    struct Entry;
    struct Route;
    bool PrepareOutgoingTransition(HWND source, DockWindowTransition& transition, DWORD action, LARGE_INTEGER groupBegin);
    void BeginOutgoingSlides(DWORD action, LARGE_INTEGER groupBegin);
    void RetireEntry(std::vector<std::unique_ptr<Entry>>::iterator entry);
    void Prune();

    HINSTANCE instance_;
    UiAnimationScheduler& scheduler_;
    OcclusionProvider occlusions_;
    DiagnosticCallback diagnostics_;
    DockAnimationProvider dockAnimation_;
    WindowEligibility eligible_;
    std::vector<std::unique_ptr<Entry>> entries_;
    std::vector<Route> routes_;
    std::vector<window_support::protocol::WindowIdentity> systemMinimizedWindows_;
    UiScheduleToken cleanupToken_ = 0;
    UiScheduleToken outgoingStartToken_ = 0;
    LARGE_INTEGER outgoingBeginTime_{};
    DWORD showDesktopAction_ = 0;
    DWORD dockBoundaryAction_ = 0;
    HWND dockBoundary_ = nullptr;
    DWORD systemMinimizeAction_ = 0;
    DWORD abandonedSystemMinimizeAction_ = 0;
    bool showDesktopRestoring_ = false;
    bool resetting_ = false;
};
}
