#pragma once

#include <windows.h>
#include <array>
#include <cstddef>

namespace snowdesktop::tray
{
UINT HoverPopupChangedMessage();

// UI-thread observer for a hovered tray icon and the previews it leaves visible.
class HoverPopup
{
public:
    HoverPopup() = default;
    ~HoverPopup();
    HoverPopup(const HoverPopup&) = delete;
    HoverPopup& operator=(const HoverPopup&) = delete;

    enum class Placement { ObserveOnly, AvoidRow, AnchorQq };
    void Watch(HWND receiver, HWND target, DWORD process, RECT iconBounds, RECT row,
        bool preferAbove, Placement placement, bool wpsHover);
    void EndHover();
    void Reset();
    bool Visible() const;
    bool Covers(HWND window) const;

private:
    static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    bool IsCandidate(HWND window) const;
    bool IsRepositionablePopup(HWND window) const;
    bool IsActivatingPreviewWindow(HWND window) const;
    bool IntersectsAnchor(HWND window) const;
    bool IsNearAnchor(HWND window) const;
    void StopWatching();
    void ClearRetainedPreviews();
    static constexpr std::size_t kPopupSlots = 4;
    struct Popup
    {
        HWND window = nullptr;
        LONG positionedHeight = 0;
        bool observedShow = false;
    };
    bool IsObservedPreview(const Popup& popup) const;
    void AvoidRow(Popup& popup, const RECT& bounds) const;
    HWND receiver_ = nullptr;
    HWND target_ = nullptr;
    DWORD process_ = 0;
    DWORD started_ = 0;
    RECT icon_{};
    RECT vicinity_{};
    RECT row_{};
    RECT workArea_{};
    LONG gap_ = 0;
    bool preferAbove_ = false;
    Placement placement_ = Placement::ObserveOnly;
    bool wpsHover_ = false;
    HWINEVENTHOOK hook_ = nullptr;
    std::array<Popup, kPopupSlots> shown_{};
    struct PreviewIdentity
    {
        HWND window = nullptr;
        DWORD thread = 0;
    };
    struct RetainedObservation
    {
        HWINEVENTHOOK hook = nullptr;
        DWORD process = 0;
        std::array<PreviewIdentity, kPopupSlots> previews{};
    } retained_;
};
}
