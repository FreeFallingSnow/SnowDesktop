#pragma once

#include "ui/render/ui_animation_scheduler.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <vector>

struct ID2D1Device;
struct IDCompositionDesktopDevice;

namespace snowdesktop
{
class WindowEdgeReveal
{
public:
    using OcclusionProvider = std::function<std::vector<RECT>(const RECT&)>;
    using DiagnosticCallback = std::function<void(const wchar_t*)>;

    WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
        OcclusionProvider occlusions, DiagnosticCallback diagnostics);
    ~WindowEdgeReveal();

    bool Start(HWND window, bool restoring, DWORD deadline, DWORD showDesktopAction,
        ID2D1Device* d2d, IDCompositionDesktopDevice* composition);
    void CancelMinimize(HWND window, DWORD deadline);
    void ObserveWindow(HWND window, DWORD event);
    void Reset();
    bool IsAnimating() const noexcept;

private:
    struct Entry;
    void Prune();

    HINSTANCE instance_;
    UiAnimationScheduler& scheduler_;
    OcclusionProvider occlusions_;
    DiagnosticCallback diagnostics_;
    std::vector<std::unique_ptr<Entry>> entries_;
    UiScheduleToken cleanupToken_ = 0;
    DWORD showDesktopAction_ = 0;
    bool showDesktopRestoring_ = false;
};
}
