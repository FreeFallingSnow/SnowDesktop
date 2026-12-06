#include "app/app.h"
#include "layout/widget_displacement.h"

// Collision-aware widget placement and displacement planning.
bool DesktopApp::PlaceWidgetWithDisplacement(size_t widgetIndex, GridCell targetCell, GridSpan targetSpan, bool isMove)
{
    if (widgetIndex < widgets_.size() && widgets_[widgetIndex].type == DesktopWidgetType::LuaStack)
        ConfigureWidgetGridLimits(widgets_[widgetIndex]);
    const auto order = BuildMonitorRenderOrder();
    snowdesktop::widget_displacement::Services services;
    services.grouped = [this](const auto& widget) { return IsGroupedWidget(widget) || widget.barPlacement.ReplacesDesktop(); };
    services.owned = [this](const auto& item) { return IsItemInAnyWidget(item); };
    services.generatePageId = [this] { return GeneratePageId(); };
    services.committed = [this] {
        // Finish page mapping before runtime pointers and persistence are rebuilt.
        ApplyPageMapping();
        LayoutItems();
        RequestLayoutSave();
    };
    return snowdesktop::widget_displacement::Place(
        {widgets_, items_, gridPages_, order, savedPageIds_, savedPageColumns_, savedPageRows_},
        widgetIndex, std::move(targetCell), targetSpan, isMove, services);
}
