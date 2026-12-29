#include "app/app.h"
#include "diagnostics/performance_trace.h"
#include "layout/widget_displacement.h"
#include <algorithm>

// Collision-aware widget placement and displacement planning.
bool DesktopApp::PlaceWidgetWithDisplacement(size_t widgetIndex, GridCell targetCell, GridSpan targetSpan, bool isMove)
{
    if (widgetIndex >= widgets_.size()) return false;
    if (widgets_[widgetIndex].type == DesktopWidgetType::LuaStack)
        ConfigureWidgetGridLimits(widgets_[widgetIndex]);
    const auto order = BuildMonitorRenderOrder();
    snowdesktop::widget_displacement::Services services;
    services.grouped = [this](const auto& widget) { return IsGroupedWidget(widget) || widget.barPlacement.ReplacesDesktop(); };
    services.owned = [this](const auto& item) { return IsItemInAnyWidget(item); };
    services.generatePageId = [this] { return GeneratePageId(); };
    // A same-page pointer move can keep the runtime tree only if placement
    // cannot move another item or change the active page or membership.
    const auto& source = widgets_[widgetIndex];
    const GridSpan oldSpan = source.gridSpan;
    const bool translate = isMove && mouseDown_ && mouseDownWidgetIndex_ == widgetIndex &&
        widgetDragOriginalCell_.pageId == source.gridCell.pageId &&
        widgetDragOriginalCell_.column == source.gridCell.column && widgetDragOriginalCell_.row == source.gridCell.row &&
        !widgetGroupTransition_.ShouldDeferPaint() && source.type != DesktopWidgetType::Guide &&
        !(source.type == DesktopWidgetType::Collection && source.scrollContainerMode &&
            (targetSpan.columns < 2 || targetSpan.rows < 2)) &&
        customDesktopVisible_ && !NativeStorageActive() && GetDesktopGrid() && !services.grouped(source) &&
        !dragSession_.HasContext() && !barWidgetPointer_.dragging && !GetOpenPopupWidget() &&
        !folderPreview_ && !layoutReload_.Pending() && !dragPagePrunePending_ && temporaryDragPageGuides_.empty() &&
        !IsRectEmpty(&source.bounds) && source.gridCell.pageId == targetCell.pageId &&
        oldSpan.columns == targetSpan.columns && oldSpan.rows == targetSpan.rows &&
        std::ranges::none_of(items_, [&](const auto& item) {
            return !item.name.empty() && (desktopAutoArrangeMode_ || item.largeIcon ||
                snowdesktop::widget_displacement::Overlaps(targetCell, targetSpan, item.gridCell, item.gridSpan)) &&
                !IsItemInAnyWidget(item);
        });
    services.committed = [this, widgetIndex, translate, oldSpan] {
        auto& widget = widgets_[widgetIndex];
        if (translate && widget.gridSpan.columns == oldSpan.columns && widget.gridSpan.rows == oldSpan.rows)
        {
            snowdesktop::performance::Scope scope("desktop", "widget.translate");
            ++layoutPassRevision_;
            widget.bounds = GetGridRect(gridPages_, widget.gridCell, widget.gridSpan);
            GetDesktopGrid()->InvalidateSlots();
            for (const auto& container : containers_)
            {
                auto* view = dynamic_cast<WidgetContainer*>(container.get());
                if (!view || view->GetWidgetData() != &widget) continue;
                if (auto* group = dynamic_cast<FileGroup*>(view))
                    group->InvalidateHostedView(FileGroup::HostedChange::Translation);
                else view->InvalidateSlots();
                break;
            }
            // The release handler restores stack projections and invalidates
            // the pointer scene after the drag-only visibility state is gone.
        }
        else
        {
            ApplyPageMapping();
            LayoutItems();
        }
        RequestLayoutSave();
    };
    return snowdesktop::widget_displacement::Place(
        {widgets_, items_, gridPages_, order, savedPageIds_, savedPageColumns_, savedPageRows_},
        widgetIndex, std::move(targetCell), targetSpan, isMove, services);
}
