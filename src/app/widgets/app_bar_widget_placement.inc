#include "dock/dock_widget_regions.h"
#include "core/dock.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "system/status_bar/status_bar.h"
#include "system/status_bar/status_bar_monitor_visibility.h"
#include "system/status_bar/status_bar_widgets.h"
#include "ui/menu/modern_menu.h"
#include "ui/input/private_pointer.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"
#include "widgets/lua_stack.h"

bool DesktopApp::IsBarWidgetPlacementDrag() const
{
    return barWidgetPointer_.dragging ||
        (widgetAction_ == WidgetAction::Move && mouseDownWidgetIndex_ < widgets_.size() &&
            widgetEngine_ && widgetEngine_->GetBarPresentation(widgets_[mouseDownWidgetIndex_].id).has_value());
}

void DesktopApp::TrackBarWidgetReveal()
{
    if (!barWidgetRevealTracker_)
        barWidgetRevealTracker_ = uiAnimationScheduler_.ScheduleInterval(16, [this](auto) {
            if (exitRequested_ || (!barWidgetPointer_.dragging && !barWidgetDesktopPreview_))
            {
                if (StopBarWidgetRevealTracking() && !exitRequested_) RefreshBarWidgetPresentation();
                return;
            }
            if (!UpdateBarWidgetReveal()) return;
            if (barWidgetPointer_.dragging) UpdateBarWidgetPointerDrop();
            else if (barWidgetDesktopPreview_) RefreshDragHintFromKeyboard();
        });
    UpdateBarWidgetReveal();
}

bool DesktopApp::UpdateBarWidgetReveal()
{
    const bool reveal = (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (reveal == barWidgetRevealHidden_) return false;
    barWidgetRevealHidden_ = reveal;
    RefreshBarWidgetPresentation();
    return true;
}

bool DesktopApp::StopBarWidgetRevealTracking()
{
    if (const auto token = std::exchange(barWidgetRevealTracker_, 0)) uiAnimationScheduler_.Cancel(token);
    return std::exchange(barWidgetRevealHidden_, false);
}

std::vector<HMONITOR> DesktopApp::BarWidgetMonitors(bool dock) const
{
    if (dock ? !generalSettings_.dockEnabled : !generalSettings_.statusBar.enabled) return {};
    const auto order = BuildMonitorRenderOrder();
    const auto& bar = generalSettings_.statusBar;
    const auto scope = dock ? dockSettings_.monitorScope : bar.monitorScope;
    const int visibility = dock ? dockSettings_.monitorVisibility : bar.monitorVisibility;
    std::vector<HMONITOR> result;
    for (size_t index = 0; index < order.size(); ++index)
    {
        const auto role = GetBarMonitorRole(index, order.size());
        if (!BarMonitorVisible(scope, visibility, role, order.size())) continue;
        RECT screen = gridPages_[order[index]].bounds;
        OffsetRect(&screen, virtualLeft_, virtualTop_);
        if (auto monitor = MonitorFromRect(&screen, MONITOR_DEFAULTTONULL)) result.push_back(monitor);
    }
    return result;
}

int DesktopApp::BarWidgetAvailableRoles(const std::vector<HMONITOR>& monitors) const
{
    int roles = 0;
    for (HMONITOR monitor : monitors)
        roles |= snowdesktop::MonitorRoleMask(BarRoleForMonitor(monitor), gridPages_.size());
    return roles;
}

std::vector<const DesktopWidget*> DesktopApp::GetBarWidgets(HMONITOR monitor, bool dock) const
{
    const auto available = BarWidgetMonitors(dock);
    if (std::find(available.begin(), available.end(), monitor) == available.end()) return {};
    const int availableRoles = BarWidgetAvailableRoles(available);
    const int roles = snowdesktop::MonitorRoleMask(BarRoleForMonitor(monitor), gridPages_.size());
    const bool preview = barWidgetRevealHidden_ ||
        (!dock && statusBar_ && statusBar_->IsMetricOrderRevealActive());
    std::vector<const DesktopWidget*> result;
    for (const auto& widget : widgets_)
    {
        const auto& placement = widget.barPlacement;
        if (placement.OnBar() && snowdesktop::IsDockWidgetPosition(placement.position) == dock &&
            (preview || snowdesktop::ResolveBarItemMonitorVisibility(
                placement.visibility, roles, availableRoles, monitor == available.front())))
            result.push_back(&widget);
    }
    std::stable_sort(result.begin(), result.end(), [](const auto* left, const auto* right) {
        return left->barPlacement.order < right->barPlacement.order;
    });
    return result;
}

std::vector<snowdesktop::DockWidgetItem> DesktopApp::GetDockWidgetItems(
    HMONITOR monitor, int thickness, unsigned dpi, bool vertical) const
{
    std::vector<snowdesktop::DockWidgetItem> result;
    if (!widgetEngine_) return result;
    for (const auto* widget : GetBarWidgets(monitor, true))
    {
        const int length = widgetEngine_->MeasureWidgetDock(widget->id, monitor, dpi, thickness, vertical);
        if (length > 0) result.push_back({widget->id,
            snowdesktop::IsTrailingWidgetPosition(widget->barPlacement.position), length});
    }
    return result;
}

void DesktopApp::DrawDockWidgetItem(ID2D1DeviceContext* context, const snowdesktop::DockWidgetItem& item,
    RECT bounds, HMONITOR monitor, unsigned dpi, bool vertical)
{
    if (widgetEngine_) widgetEngine_->RenderWidgetDock(item.id, context, bounds, monitor, dpi, vertical,
        CurrentDockAppearance(monitor).contentTheme);
}

std::vector<snowdesktop::StatusBarWidgetItem> DesktopApp::GetStatusBarWidgetItems(
    HMONITOR monitor, bool merged, UINT dpi, int height) const
{
    std::vector<snowdesktop::StatusBarWidgetItem> result;
    if (!widgetEngine_) return result;
    for (const auto* widget : GetBarWidgets(monitor, false))
    {
        const auto data = widgetEngine_->GetBarPresentation(widget->id);
        if (!data || (!data->statusContent && data->statusGlyph.empty())) continue;
        const int length = widgetEngine_->MeasureWidgetStatusBar(widget->id, monitor, dpi, height);
        if (length <= 0) continue;
        const auto position = data->statusContent ? snowdesktop::WidgetBarPosition::StatusMixed :
            widget->barPlacement.position == snowdesktop::WidgetBarPosition::StatusMixed ?
                snowdesktop::WidgetBarPosition::StatusLeading : widget->barPlacement.position;
        snowdesktop::StatusBarWidgetItem item{widget->id, data->title, data->statusGlyph, position, length, {}};
        item.render = [this, id = widget->id, monitor, dpi](ID2D1DeviceContext* context, RECT bounds) {
            if (widgetEngine_ && statusBar_)
                widgetEngine_->RenderWidgetStatusBar(id, context, bounds, monitor, dpi,
                    statusBar_->AppearanceForMonitor(monitor).contentTheme);
        };
        result.push_back(std::move(item));
    }
    if (merged)
        for (const auto* widget : GetBarWidgets(monitor, true))
        {
            const int length = widgetEngine_->MeasureWidgetDock(widget->id, monitor, dpi, height, false);
            if (length <= 0) continue;
            const auto data = widgetEngine_->GetBarPresentation(widget->id);
            if (!data) continue;
            result.push_back({widget->id, data->title, {}, widget->barPlacement.position, length,
                [this, id = widget->id, monitor, dpi](ID2D1DeviceContext* context, RECT bounds) {
                    if (widgetEngine_) widgetEngine_->RenderWidgetDock(id, context, bounds, monitor, dpi, false,
                        CurrentDockAppearance(monitor).contentTheme);
                }});
        }
    return result;
}

void DesktopApp::RefreshBarWidgetPresentation()
{
    InvalidateDockContainers();
    UpdateFloatingDockWindowBounds(false);
    if (statusBar_) statusBar_->RefreshWidgets();
    InvalidateFloatingDockWindow(false);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

RECT DesktopApp::BarWidgetDropMarker() const
{
    if (!barWidgetDrop_ || !snowdesktop::IsDockWidgetPosition(barWidgetDrop_->position)) return {};
    RECT marker = barWidgetDrop_->marker;
    OffsetRect(&marker, -virtualLeft_, -virtualTop_);
    return marker;
}

void DesktopApp::SetBarWidgetDropTarget(std::optional<snowdesktop::BarWidgetDropTarget> target)
{
    const RECT oldDockMarker = BarWidgetDropMarker();
    barWidgetDrop_ = std::move(target);
    const RECT newDockMarker = BarWidgetDropMarker();
    if (!EqualRect(&oldDockMarker, &newDockMarker))
        InvalidateFloatingDockWindow(false);
    if (statusBar_) statusBar_->SetWidgetDropMarker(barWidgetDrop_ ? barWidgetDrop_->marker : RECT{});
}

std::optional<snowdesktop::BarWidgetDropTarget> DesktopApp::FindBarWidgetDropTarget(
    const std::wstring& id, POINT desktopPoint) const
{
    if (!widgetEngine_) return {};
    const auto data = widgetEngine_->GetBarPresentation(id);
    if (!data) return {};
    const POINT screen{desktopPoint.x + virtualLeft_, desktopPoint.y + virtualTop_};
    if (statusBar_)
        if (auto target = statusBar_->FindWidgetDropTarget(screen,
            !data->statusContent && !data->statusGlyph.empty(), data->dock, data->statusContent,
            [this, &id](snowdesktop::WidgetBarPosition position, HMONITOR monitor, UINT dpi, int height) -> LONG {
                return snowdesktop::IsDockWidgetPosition(position)
                    ? widgetEngine_->MeasureWidgetDock(id, monitor, dpi, height, false)
                    : widgetEngine_->MeasureWidgetStatusBar(id, monitor, dpi, height);
            }))
            return target;
    if (!data->dock) return {};
    for (const auto& entry : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(entry.get());
        if (!dock || !IsDockContainerInteractionVisible(dock)) continue;
        if (auto target = dock->WidgetDropTarget(desktopPoint, id))
        {
            OffsetRect(&target->marker, virtualLeft_, virtualTop_);
            return snowdesktop::BarWidgetDropTarget{
                target->trailing ? snowdesktop::WidgetBarPosition::DockTrailing :
                    snowdesktop::WidgetBarPosition::DockLeading,
                target->index, target->marker, target->neighbor, target->afterNeighbor};
        }
    }
    return {};
}

void DesktopApp::UpdateBarWidgetMixedOrder(std::wstring_view id, const snowdesktop::BarWidgetDropTarget* target)
{
    if (!settingsController_) return;
    auto settings = settingsController_->Snapshot()->values.general;
    auto& order = settings.statusBar.metricOrder;
    const std::string key = std::string(snowdesktop::kStatusBarMetricWidgetPrefix) + WideToUtf8(std::wstring(id));
    if (target && target->mixedNeighbor == key && std::find(order.begin(), order.end(), key) != order.end()) return;
    const auto previous = order;
    std::erase(order, key);
    if (target)
    {
        auto at = std::find(order.begin(), order.end(), target->mixedNeighbor);
        if (at != order.end() && target->afterNeighbor) ++at;
        order.insert(at, key);
    }
    if (order == previous) return;
    settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
    uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
        if (settingsController_) (void)settingsController_->FlushPending();
    });
}

bool DesktopApp::CommitBarWidgetDrop(
    const std::wstring& id, const snowdesktop::BarWidgetDropTarget& target)
{
    auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgetEngine_) return false;
    const auto data = widgetEngine_->GetBarPresentation(id);
    const bool dock = snowdesktop::IsDockWidgetPosition(target.position);
    const bool mixed = target.position == snowdesktop::WidgetBarPosition::StatusMixed;
    if (!data || (dock ? !data->dock :
        mixed ? !data->statusContent : data->statusContent || data->statusGlyph.empty()) ||
        BarWidgetMonitors(dock).empty()) return false;
    const bool shortcut = !dock && data->statusShortcut;
    std::optional<GridCell> desktopCell;
    if (shortcut && widgets_[index].gridCell.pageId.empty() && !IsGroupedWidget(widgets_[index]))
    {
        std::optional<POINT> desktopPoint;
        if (!IsRectEmpty(&target.marker))
            desktopPoint = POINT{(target.marker.left + target.marker.right) / 2 - virtualLeft_,
                (target.marker.top + target.marker.bottom) / 2 - virtualTop_};
        desktopCell = FindBarWidgetReturnCell(widgets_[index], desktopPoint);
        if (!desktopCell) return false;
    }

    // A mapped member can become a bar-only component. Retain the old stack
    // objects until LayoutItems has rebuilt the desktop wrappers.
    std::vector<DesktopWidget> retiredWidgets;
    if (!shortcut)
        if (const auto owner = snowdesktop::lua_stack::Owner(widgets_, id); owner < widgets_.size())
        {
            retiredWidgets = widgets_;
            retiredWidgets[index].gridSpan = retiredWidgets[owner].gridSpan;
            std::erase(retiredWidgets[owner].childWidgetIds, id);
            snowdesktop::lua_stack::Normalize(retiredWidgets);
            snowdesktop::lua_stack::Dissolve(retiredWidgets);
            const auto member = std::find_if(retiredWidgets.begin(), retiredWidgets.end(),
                [&](const auto& candidate) { return candidate.id == id; });
            if (member == retiredWidgets.end()) return false;
            index = static_cast<size_t>(member - retiredWidgets.begin());
            widgets_.swap(retiredWidgets);
            keyboardNavInsideWidget_ = false;
            keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
        }

    auto& widget = widgets_[index];
    const bool wasMixed = widget.barPlacement.position == snowdesktop::WidgetBarPosition::StatusMixed;
    std::vector<DesktopWidget*> order;
    for (auto& entry : widgets_)
        if (entry.barPlacement.position == target.position)
            order.push_back(&entry);
    std::stable_sort(order.begin(), order.end(), [](const auto* left, const auto* right) {
        return left->barPlacement.order < right->barPlacement.order;
    });
    size_t insertion = std::min(target.index, order.size());
    if (!target.neighbor.empty())
    {
        const auto neighbor = std::find_if(order.begin(), order.end(), [&](const auto* entry) {
            return entry->id == target.neighbor;
        });
        if (neighbor != order.end())
            insertion = static_cast<size_t>(neighbor - order.begin()) + (target.afterNeighbor ? 1 : 0);
    }
    if (auto before = std::find(order.begin(), order.end(), &widget); before != order.end())
    {
        if (static_cast<size_t>(before - order.begin()) < insertion) --insertion;
        order.erase(before);
    }
    order.insert(order.begin() + static_cast<std::ptrdiff_t>(insertion), &widget);
    if (!widget.barPlacement.OnBar()) widget.barPlacement.visibility = kAllBarMonitorRoles;
    widget.barPlacement.position = target.position;
    widget.barPlacement.shortcut = shortcut;
    if (desktopCell) widget.gridCell = *desktopCell;
    if (!shortcut)
    {
        widget.gridCell = {};
        widget.bounds = {};
        widget.selected = false;
    }
    for (size_t position = 0; position < order.size(); ++position)
        order[position]->barPlacement.order = static_cast<int>(position);
    widgetEngine_->SetWidgetBarVisible(id, true);
    if (mixed || wasMixed) UpdateBarWidgetMixedOrder(id, mixed ? &target : nullptr);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    RefreshBarWidgetPresentation();
    return true;
}

std::optional<GridCell> DesktopApp::FindBarWidgetDesktopDropCell(const std::wstring& id, POINT point) const
{
    const POINT screen{point.x + virtualLeft_, point.y + virtualTop_};
    const auto* page = GridPageFromPoint(point);
    if (!customDesktopVisible_ || !page || !PtInRect(&page->workArea, point) ||
        GetDockContainerAtPoint(point) || IsExternalDropWindowAt(point) || IsPointOccludedByOpenPopup(point) ||
        (statusBar_ && statusBar_->ContainsPoint(screen))) return {};
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size()) return {};
    const auto& widget = widgets_[index];
    const GridCell cell = widget.barPlacement.ReplacesDesktop()
        ? ResolveGridSpanDragCell(gridPages_, point, {0.5, 0.5}, widget.gridSpan, page)
        : ResolveLuaWidgetFrameOwner(widget).gridCell;
    return cell.pageId.empty() ? std::nullopt : std::optional{cell};
}

void DesktopApp::SetBarWidgetDesktopDropCell(std::optional<GridCell> cell)
{
    const auto previous = std::exchange(barWidgetDesktopDropCell_, std::move(cell));
    if (!previous && !barWidgetDesktopDropCell_) return;
    if (previous && barWidgetDesktopDropCell_ && previous->pageId == barWidgetDesktopDropCell_->pageId &&
        previous->column == barWidgetDesktopDropCell_->column && previous->row == barWidgetDesktopDropCell_->row) return;
    if (!hwnd_) return;

    const auto index = FindWidgetIndexById(barWidgetPointer_.id);
    if (index >= widgets_.size())
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const auto& widget = widgets_[index];
    const auto& frameOwner = widget.barPlacement.shortcut ? ResolveLuaWidgetFrameOwner(widget) : widget;
    const auto invalidate = [&](const std::optional<GridCell>& target) {
        if (!target) return;
        DesktopWidget frame;
        frame.gridCell = *target;
        frame.bounds = GetGridRect(gridPages_, *target, frameOwner.gridSpan);
        if (IsRectEmpty(&frame.bounds)) return;
        RECT damage = UnionCopy(frame.bounds, GetExpandedWidgetFrameRect(frame));
        InflateRect(&damage, 4, 4);
        InvalidateRect(hwnd_, &damage, FALSE);
    };
    invalidate(previous);
    invalidate(barWidgetDesktopDropCell_);
}

std::optional<GridCell> DesktopApp::FindBarWidgetReturnCell(
    const DesktopWidget& widget, std::optional<POINT> desktopPoint)
{
    std::unordered_set<std::wstring> occupied;
    for (const auto& other : widgets_)
        if (other.id != widget.id && !other.gridCell.pageId.empty() &&
            !other.barPlacement.ReplacesDesktop() && !IsGroupedWidget(other))
            MarkGridArea(occupied, other.gridCell, other.gridSpan);
    for (const auto& item : items_)
        if (!item.name.empty() && !item.gridCell.pageId.empty() && item.gridCell.pageId != kDockPageId &&
            !IsItemInAnyWidget(item))
            MarkGridArea(occupied, item.gridCell, item.gridSpan);

    const auto* preferred = desktopPoint ? GridPageFromPoint(*desktopPoint) : GetFirstPageGridPage();
    GridCell cell;
    if (!FindDockReturnCell(occupied, preferred ? preferred->id : L"", 0, widget.gridSpan, cell))
        return {};
    return cell;
}

bool DesktopApp::RemoveBarWidgetPlacement(const std::wstring& id, std::optional<GridCell> desktopCell,
    std::optional<POINT> desktopPoint)
{
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgets_[index].barPlacement.OnBar()) return false;
    auto& widget = widgets_[index];
    const bool restoreDesktop = widget.barPlacement.ReplacesDesktop();
    std::optional<GridCell> returnCell;
    if (restoreDesktop && !desktopCell)
    {
        returnCell = FindBarWidgetReturnCell(widget, desktopPoint);
        if (!returnCell) return false;
    }
    const auto previous = widget.barPlacement;
    widget.barPlacement = {};
    if (restoreDesktop && desktopCell)
    {
        if (!PlaceWidgetWithDisplacement(index, *desktopCell, widget.gridSpan, false))
        {
            widgets_[index].barPlacement = previous;
            return false;
        }
    }
    else
    {
        if (returnCell) widget.gridCell = *returnCell;
        ApplyPageMapping();
        LayoutItems();
        RequestLayoutSave();
    }
    if (widgetEngine_) widgetEngine_->SetWidgetBarVisible(id, false);
    if (previous.position == snowdesktop::WidgetBarPosition::StatusMixed)
        UpdateBarWidgetMixedOrder(id, nullptr);
    RefreshBarWidgetPresentation();
    return true;
}

void DesktopApp::ShowBarWidgetMenu(const std::wstring& id, HWND owner, POINT screen, RECT bounds)
{
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size()) return;
    const auto placement = widgets_[index].barPlacement;
    const auto packageId = widgets_[index].packageId;
    const auto type = widgets_[index].type;
    const bool dock = snowdesktop::IsDockWidgetPosition(placement.position);
    const auto monitor = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
    const auto currentIndex = [&] {
        const auto current = FindWidgetIndexById(id);
        return current < widgets_.size() && widgets_[current].type == type &&
            widgets_[current].packageId == packageId && widgets_[current].barPlacement.position == placement.position
            ? current : widgets_.size();
    };
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    PrepareMenuIconsForPoint(screen);
    constexpr UINT firstRole = 1, moveOut = 4, barSettings = 5;

    if (settingsWindow_)
        AppendWidgetContextMenuQuickAction(menu, kContextWidgetEdit,
            _LW("app.interact.detailed_settings"), L"\uF6A9");
    AppendWidgetContextMenuQuickAction(menu, kContextWidgetDelete,
        _LW("app.lua_stack.remove_current"), L"\uF34C");
    AppendWidgetContextMenuQuickAction(menu, moveOut, _LW("app.lua_stack.release"), L"\uF582");
    if (GetMenuItemCount(menu) > 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const POINT local{screen.x - bounds.left, screen.y - bounds.top};
    const auto authorItems = widgetEngine_ ? widgetEngine_->GetContextMenu(id,
        local.x, local.y, dock ? "dock" : "statusBar", true, nullptr, monitor) :
        std::vector<LuaWidgetMenuItem>{};
    std::vector<LuaWidgetMenuItem> authorActions;
    if (!AppendLuaWidgetContextMenuItems(menu, id, authorItems, authorActions))
    {
        ClearMenuIcons();
        DestroyMenu(menu);
        return;
    }

    if (!authorActions.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (HMENU range = CreatePopupMenu())
    {
        const int available = BarWidgetAvailableRoles(BarWidgetMonitors(dock));
        for (UINT i = 0; i < std::size(kBarMonitorRoleLabels); ++i)
        {
            const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(i));
            const auto flags = MF_STRING | ((placement.visibility & bit) ? MF_CHECKED : 0) |
                (snowdesktop::CanChangeBarItemMonitorVisibility(placement.visibility,
                    placement.visibility ^ bit, available) ? 0 : MF_GRAYED);
            AppendMenuW(range, flags, firstRole + i, _LW(kBarMonitorRoleLabels[i]));
        }
        const auto rangeCommand = reinterpret_cast<UINT_PTR>(range);
        if (AppendMenuW(menu, MF_POPUP, rangeCommand, _LW("settings.dock.monitor")))
            SetMenuItemIcon(menu, rangeCommand, L"\uF359", MenuIconFont::FluentRegular); // desktop_20
        else
            DestroyMenu(range);
    }
    if (settingsWindow_ && AppendMenuW(menu, MF_STRING, barSettings,
        _LW(dock ? "winx.dockSettings" : "statusBar.menu.settings")))
        SetMenuItemIcon(menu, barSettings, L"\uF6A9", MenuIconFont::FluentRegular);

    const auto anchor = GetBarWidgetPopupAnchor(owner, monitor, screen, bounds);
    std::vector<std::unique_ptr<MenuIconEntry>> refreshIcons;
    const auto isScopeCommand = [](UINT command) {
        return command >= firstRole && command - firstRole < std::size(kBarMonitorRoleLabels);
    };
    const auto applyMenuCommand = [&](UINT command, std::vector<snowdesktop::modern_menu::Item>& items) {
        if (isScopeCommand(command))
        {
            const auto current = currentIndex();
            if (current >= widgets_.size()) return true;
            const int available = BarWidgetAvailableRoles(BarWidgetMonitors(dock));
            const int previous = widgets_[current].barPlacement.visibility;
            const int requested = previous ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(command - firstRole));
            const bool changed = snowdesktop::CanChangeBarItemMonitorVisibility(previous, requested, available);
            const int selection = changed ? requested : previous;
            snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
                if (!isScopeCommand(item.command)) return;
                const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(item.command - firstRole));
                item.checked = (selection & bit) != 0;
                item.enabled = snowdesktop::CanChangeBarItemMonitorVisibility(selection, selection ^ bit, available);
            });
            if (changed)
            {
                widgets_[current].barPlacement.visibility = selection;
                RequestLayoutSave();
                RefreshBarWidgetPresentation();
            }
            return true;
        }
        if (command < kContextLuaWidgetMenuFirst) return false;
        const auto actionIndex = static_cast<std::size_t>(command - kContextLuaWidgetMenuFirst);
        if (actionIndex >= authorActions.size() || !authorActions[actionIndex].keepOpen) return false;
        const auto selected = authorActions[actionIndex];
        const bool invoked = widgetEngine_ && currentIndex() < widgets_.size() &&
            widgetEngine_->InvokeMenu(id, selected, &anchor);
        if (invoked && widgetEngine_ && currentIndex() < widgets_.size())
        {
            const auto updated = widgetEngine_->GetContextMenu(id, local.x, local.y,
                dock ? "dock" : "statusBar", true, &selected, monitor);
            if (RefreshLuaWidgetContextMenuItems(id, authorItems, updated, authorActions, refreshIcons, items))
                return true;
        }
        snowdesktop::modern_menu::DismissActive();
        return true;
    };
    const UINT command = ShowModernMenu(menu, screen, owner, false, false, nullptr, applyMenuCommand,
        {}, {}, nullptr, {}, false, 0, 0, {}, false, nullptr, [this, owner](auto& options) {
            // A scope toggle can hide the source surface during its own menu session.
            if (!controlHwnd_) return;
            options.zOrderOwner = controlHwnd_;
            options.topmost = options.topmost || (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        });
    ClearMenuIcons();
    DestroyMenu(menu);
    const auto current = currentIndex();
    if (current >= widgets_.size()) return;
    if (command == barSettings)
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
            dock ? snowdesktop::SettingsPage::Dock : snowdesktop::SettingsPage::StatusBar));
    else if (command == kContextWidgetEdit) ShowWidgetEditorHost(current);
    else if (command == kContextWidgetDelete)
        DeleteWidgetFromContextMenu(id, packageId, type, screen, placement.position);
    else if (command == moveOut)
        RemoveBarWidgetPlacement(id, {}, POINT{screen.x - virtualLeft_, screen.y - virtualTop_});
    else if (widgetEngine_ && command >= kContextLuaWidgetMenuFirst &&
        command - kContextLuaWidgetMenuFirst < authorActions.size())
        widgetEngine_->InvokeMenu(id, authorActions[command - kContextLuaWidgetMenuFirst], &anchor);
}

LuaWidgetBarPopupAnchor DesktopApp::GetBarWidgetPopupAnchor(HWND source, HMONITOR monitor,
    POINT screen, RECT bounds) const
{
    LuaWidgetBarPopupAnchor anchor{bounds,
        generalSettings_.statusBar.MonitorLayout(BarRoleForMonitor(monitor)).position};
    OffsetRect(&anchor.bounds, -virtualLeft_, -virtualTop_);
    if (statusBar_ && statusBar_->InteractionWindow(monitor) == source)
    {
        RECT strip{};
        if (GetWindowRect(source, &strip))
        {
            anchor.bounds.top = strip.top - virtualTop_;
            anchor.bounds.bottom = strip.bottom - virtualTop_;
        }
    }
    else if (const auto* dock = GetDockContainerAtPoint({screen.x - virtualLeft_, screen.y - virtualTop_}))
        anchor.edge = dock->Position();
    return anchor;
}

bool DesktopApp::RouteBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT screen,
    std::wstring_view hit, RECT bounds)
{
    const auto invoke = [&](const std::wstring& id, bool keyboard) {
        const auto index = FindWidgetIndexById(id);
        if (!widgetEngine_ || index >= widgets_.size()) return false;
        const auto monitor = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
        const bool dockWidget = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
        const auto anchor = GetBarWidgetPopupAnchor(source, monitor, screen, bounds);
        const int x = screen.x - bounds.left;
        const int y = screen.y - bounds.top;
        if (dockWidget) return widgetEngine_->InvokeWidgetDockAction(id, monitor, x, y, anchor);
        if (!keyboard && widgetEngine_->InvokeWidgetStatusBarAction(id, monitor, x, y, anchor)) return true;
        return widgetEngine_->OpenStatusBarWidgetPanel(id, anchor, monitor, GetDpiForWindow(source));
    };
    constexpr WPARAM buttons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
    if (widgetEngine_ && message == WM_MOUSELEAVE)
    {
        widgetEngine_->UpdateBarInteractionHover(source);
        return false;
    }
    if (widgetEngine_ && message == WM_MOUSEMOVE && !(keys & buttons) && barWidgetPointer_.id.empty())
    {
        const auto index = hit.empty() ? widgets_.size() : FindWidgetIndexById(std::wstring(hit));
        if (index < widgets_.size())
            widgetEngine_->UpdateBarInteractionHover(source, hit,
                MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST),
                screen.x - bounds.left, screen.y - bounds.top,
                snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position));
        else widgetEngine_->UpdateBarInteractionHover(source);
        return false;
    }
    if (message == WM_KEYDOWN && keys == VK_RETURN && !hit.empty() && widgetEngine_)
        return invoke(std::wstring(hit), true);
    if (barWidgetPointer_.window == source &&
        (message == WM_LBUTTONDOWN || message == WM_MBUTTONDOWN || message == WM_RBUTTONUP)) return true;
    if (message == WM_RBUTTONUP && !hit.empty())
    {
        ShowBarWidgetMenu(std::wstring(hit), source, screen, bounds);
        return true;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_MBUTTONDOWN) && !hit.empty())
    {
        if (!barWidgetPointer_.id.empty()) return true;
        if (mouseDown_ || dragSession_.HasContext() || widgetAction_ != WidgetAction::None) return false;
        if (widgetEngine_) widgetEngine_->UpdateBarInteractionHover(source);
        snowdesktop::private_pointer::SetPointerCapture(source);
        if (snowdesktop::private_pointer::Capture() != source) return false;
        const UINT mask = message == WM_MBUTTONDOWN ? MK_MBUTTON : MK_LBUTTON;
        barWidgetPointer_ = {std::wstring(hit), source, screen, mask, false, screen};
        return true;
    }
    if (barWidgetPointer_.id.empty() || barWidgetPointer_.window != source) return false;
    if (message == WM_MOUSEMOVE && !(keys & barWidgetPointer_.buttonMask))
    {
        const int button = barWidgetPointer_.buttonMask == MK_MBUTTON ? VK_MBUTTON :
            (GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON);
        if ((HIWORD(GetQueueStatus(QS_MOUSEBUTTON)) & QS_MOUSEBUTTON) ||
            (snowdesktop::private_pointer::AsyncKeyState(button) & 0x8000)) return true;
        message = WM_CANCELMODE;
    }
    if (message == WM_MOUSEMOVE)
    {
        barWidgetPointer_.lastPoint = screen;
        const auto start = barWidgetPointer_.start;
        if (!barWidgetPointer_.dragging && (std::abs(start.x - screen.x) >= GetSystemMetrics(SM_CXDRAG) ||
            std::abs(start.y - screen.y) >= GetSystemMetrics(SM_CYDRAG)))
            barWidgetPointer_.dragging = true;
        if (barWidgetPointer_.dragging)
        {
            TrackBarWidgetReveal();
            UpdateBarWidgetPointerDrop();
        }
        return true;
    }
    const UINT release = barWidgetPointer_.buttonMask == MK_MBUTTON ? WM_MBUTTONUP : WM_LBUTTONUP;
    if (message == release || message == WM_CAPTURECHANGED || message == WM_CANCELMODE)
    {
        const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
        const bool dropping = barWidgetPointer_.dragging && message == release;
        if (dropping)
        {
            UpdateBarWidgetReveal();
            if (!barWidgetPointer_.dragging || barWidgetPointer_.window != source) return true;
        }
        const auto target = dropping
            ? FindBarWidgetDropTarget(barWidgetPointer_.id, desktop) : std::nullopt;
        const auto cell = dropping && !target ? FindBarWidgetDesktopDropCell(barWidgetPointer_.id, desktop) : std::nullopt;
        SetBarWidgetDesktopDropCell({});
        const auto drag = std::exchange(barWidgetPointer_, {});
        const bool revealed = StopBarWidgetRevealTracking();
        SetBarWidgetDropTarget({});
        HideDragHintWindow();
        if (snowdesktop::private_pointer::Capture() == source) snowdesktop::private_pointer::ReleasePointerCapture();
        if (drag.dragging)
        {
            bool committed = false;
            if (dropping)
            {
                if (target) committed = CommitBarWidgetDrop(drag.id, *target);
                else if (cell) committed = RemoveBarWidgetPlacement(drag.id, cell);
            }
            if (revealed && !committed) RefreshBarWidgetPresentation();
        }
        else if (message == WM_LBUTTONUP && hit == drag.id && widgetEngine_)
            invoke(drag.id, false);
        return true;
    }
    return message == WM_LBUTTONUP || message == WM_MBUTTONUP;
}

void DesktopApp::UpdateBarWidgetPointerDrop()
{
    if (!barWidgetPointer_.dragging) return;
    const auto& screen = barWidgetPointer_.lastPoint;
    const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
    SetBarWidgetDropTarget(FindBarWidgetDropTarget(barWidgetPointer_.id, desktop));
    SetBarWidgetDesktopDropCell(barWidgetDrop_ ? std::nullopt :
        FindBarWidgetDesktopDropCell(barWidgetPointer_.id, desktop));
    if (barWidgetDrop_) ShowBarWidgetDropHint(desktop);
    else if (barWidgetDesktopDropCell_) ShowDragHintWindow(desktop, _LW("core.drag.move_widget"));
    else HideDragHintWindow();
}

void DesktopApp::ShowBarWidgetDropHint(POINT point)
{
    if (!barWidgetDrop_) return;
    const char* surface = snowdesktop::IsDockWidgetPosition(barWidgetDrop_->position)
        ? "settings.nav.dock" : "settings.nav.statusBar";
    std::wstring hint = _LW(surface);
    hint += L" · ";
    hint += _LW("core.drag.bar_show_hidden_hint");
    ShowDragHintWindow(point, hint, barWidgetRevealHidden_);
}

bool DesktopApp::RouteDockBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT desktop)
{
    const POINT screen{desktop.x + virtualLeft_, desktop.y + virtualTop_};
    const auto* dock = GetDockContainerAtPoint(desktop);
    if (dock)
        if (auto hit = dock->WidgetAtPoint(desktop))
        {
            OffsetRect(&hit->contentBounds, virtualLeft_, virtualTop_);
            return RouteBarWidgetPointer(source, message, keys, screen, hit->id, hit->contentBounds);
        }
    return RouteBarWidgetPointer(source, message, keys, screen, {}, {});
}
