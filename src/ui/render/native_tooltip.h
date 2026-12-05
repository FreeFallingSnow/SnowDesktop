#pragma once
#include "native_tooltip_state.h"
#include "theme/personalization.h"
#include <functional>
#include <memory>
#include <optional>

struct IDCompositionDesktopDevice;
struct IDWriteFactory;
struct ID2D1DeviceContext;

namespace snowdesktop
{
struct NativeTooltipTextLayout;
// Tooltip windows do not own a hover target. Resolve the source host before
// hit-testing that host's content at the live pointer position.
HWND ResolveNativeTooltipHoverWindow(HWND hit);

// UI-thread-only, nonactivating popup; owns no graphics device or worker.
// The owner must Hide on drag/menu/fullscreen/target removal and Close
// before destroying its HWND. Configure again after graphics device recovery.
class NativeTooltip final
{
public:
    using DrawBackground = std::function<void(ID2D1DeviceContext*, RECT,
        const PersonalizationSettings&, float)>;
    using OnPanelPlaced = std::function<void(RECT)>;
    NativeTooltip();
    ~NativeTooltip();
    NativeTooltip(const NativeTooltip&) = delete;
    NativeTooltip& operator=(const NativeTooltip&) = delete;
    void Configure(HWND owner, IDCompositionDesktopDevice* composition,
        IDWriteFactory* text, const PersonalizationSettings& appearance,
        DrawBackground drawBackground = {});
    // A repeated key only updates content/geometry: no Hide, ShowWindow, or
    // hover timer restart. Immediate promotes an existing delayed tooltip.
    // A specified gap is measured to the visible panel, in DIPs.
    // The placement callback receives the visible panel in screen pixels.
    void SetTarget(std::string key, std::wstring body, RECT screenAnchor,
        NativeTooltipPlacement placement = NativeTooltipPlacement::Below,
        bool immediate = false, std::wstring title = {}, std::optional<int> visibleGapDip = {},
        OnPanelPlaced onPlaced = {});
    // Use the caller's screen-space panel bounds and measured text in pixels.
    void ShowAt(std::wstring body, RECT screenBounds,
        const NativeTooltipTextLayout& measured, bool allowCapture = false);
    bool SetOpacity(float opacity);
    void Hide();
    void Close();
    void Invalidate();
    bool Visible() const;
    HWND Window() const;
    // Restore the still-hovered tooltip above a popup that has just been shown.
    static void RestackHoveredAbove(HWND popup);
    // Drag feedback remains visible throughout capture/OLE.
    void SetDragFeedback(bool enabled);
    // Menu-owned hints remain visible while the modal menu holds capture.
    // The menu must hide/close them on hover changes and before it returns.
    void SetMenuFeedback(bool enabled);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
