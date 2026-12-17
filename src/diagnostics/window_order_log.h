#pragma once

#include <windows.h>

namespace snowdesktop
{
class StatusBar;
class UiAnimationScheduler;
namespace modern_menu { struct EventPump; }

namespace diagnostics::window_order
{
// Called on the host UI thread after the existing observers deliver their events.
void ObservePress(UiAnimationScheduler& scheduler, const StatusBar* bar, POINT point, DWORD time);
void ObserveForeground(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time);
void ObserveDockActivation(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, bool restoring);
void ObserveTrayMenu(modern_menu::EventPump& pump, HWND panel);

// Scope a single native ordering operation, including fallback and early
// returns. Capture both sides before touching the rotating file sink.
class LayerChange final
{
public:
    LayerChange(const wchar_t* operation, HWND subject, HWND anchor, HWND backdrop = nullptr) noexcept;
    ~LayerChange() noexcept;
    LayerChange(const LayerChange&) = delete;
    LayerChange& operator=(const LayerChange&) = delete;

private:
    struct Sample
    {
        HWND foreground = nullptr, ordinary = nullptr, topmost = nullptr;
        int subjectZ = -1, backdropZ = -1, anchorZ = -1, foregroundZ = -1;
        bool subjectTop = false, backdropTop = false, stable = false;
        bool operator==(const Sample&) const = default;
    };
    Sample Capture() const noexcept;
    const wchar_t* operation_ = nullptr;
    const wchar_t* surface_ = nullptr;
    HWND subject_, anchor_, backdrop_;
    DWORD started_ = 0;
    Sample before_;
};
}
}
