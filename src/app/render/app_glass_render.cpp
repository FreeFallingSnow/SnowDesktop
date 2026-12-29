#include "app/app.h"
#include "app/popup/popup_resize_transition.h"
#include "common/l10n.h"
#include "widget/preview/widget_preview_stage.h"

// Edge-highlight rendering is independent from glass diagnostics.

bool DesktopApp::DrawEdgeHighlight(ID2D1DeviceContext* ctx, RECT frame,
    float radius, D2D1_COLOR_F color, float strokeWidth,
    float effectStrength, const snowdesktop::EdgeLightSettings& edgeLight)
{
    const auto* motion = renderingFloatingPopup_ && EqualRect(&frame, &floatingPopupCollectionRegion_)
        ? GetCollectionPopupResizeTransition() : nullptr;
    return snowdesktop::widget_preview::DrawEdgeHighlight(
        ctx, frame, radius, color, strokeWidth, effectStrength, edgeLight,
        snowdesktop::widget_preview::HighlightEdge::All, true, nullptr,
        motion ? &motion->RimReference() : nullptr);
}

/** @brief 返回设置界面显示的原生毛玻璃合成状态。 */
std::wstring DesktopApp::GetGlassBackendStatusText() const
{
    if (desktopBackdropCompositor_.IsAvailable())
    {
        std::wstring status = _LW("glass.dwm_enabled");
        status += _LW("glass.glass_panel");
        status += std::to_wstring(desktopBackdropCompositor_.PanelCount());
        status += _LW("glass.syncing");
        return status;
    }

    std::wstring status = _LW("glass.dwm_unavailable");
    if (!desktopBackdropCompositor_.LastError().empty())
    {
        status += L"：";
        status += desktopBackdropCompositor_.LastError();
    }
    return status;
}
