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

    WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
        OcclusionProvider occlusions);
    ~WindowEdgeReveal();

    void ConfigureHotkey(HWND owner, UINT modifiers, UINT virtualKey);
    bool MatchesHotkey(UINT modifiers, UINT virtualKey) const noexcept;
    void Toggle(ID2D1Device* d2d, IDCompositionDesktopDevice* composition);
    void ObserveWindow(HWND window, DWORD event);
    void RestoreImmediately();
    bool OwnsMinimize(HWND window) const noexcept;

private:
    struct Entry;

    void BeginRestore(HWND preserveForeground = nullptr);
    void Refresh();
    void ScheduleRefresh();
    void Restore(Entry& entry);
    void IssueMinimize(Entry& entry);
    void ShowMarker(Entry& entry);
    void CloseMarker(Entry& entry);
    void PreserveForeground();
    static LRESULT CALLBACK MarkerProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

    HINSTANCE instance_;
    UiAnimationScheduler& scheduler_;
    OcclusionProvider occlusions_;
    std::vector<std::unique_ptr<Entry>> entries_;
    HWND hotkeyOwner_ = nullptr;
    UINT hotkeyModifiers_ = 0;
    UINT hotkeyVirtualKey_ = 0;
    HWND preserveForeground_ = nullptr;
    UiScheduleToken refreshToken_ = 0;
    bool restoring_ = false;
};
}
