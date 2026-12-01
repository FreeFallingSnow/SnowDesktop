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

bool DesktopApp::IsBarWidgetPlacementDrag() const
{
    return barWidgetPointer_.dragging ||
        (widgetAction_ == WidgetAction::Move && mouseDownWidgetIndex_ < widgets_.size() &&
            widgetEngine_ && widgetEngine_->GetBarPresentation(widgets_[mouseDownWidgetIndex_].id).has_value());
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
    const bool preview = IsBarWidgetPlacementDrag() ||
        (!dock && statusBar_ && statusBar_->IsMetricOrderDragActive());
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

std::optional<snowdesktop::BarWidgetDropTarget> DesktopApp::FindBarWidgetDropTarget(
    const std::wstring& id, POINT desktopPoint) const
{
    if (!widgetEngine_) return {};
    const auto data = widgetEngine_->GetBarPresentation(id);
    if (!data) return {};
    const POINT screen{desktopPoint.x + virtualLeft_, desktopPoint.y + virtualTop_};
    if (statusBar_)
        if (auto target = statusBar_->FindWidgetDropTarget(screen,
            !data->statusContent && !data->statusGlyph.empty(), data->dock, data->statusContent))
            return target;
    if (!data->dock) return {};
    for (const auto& entry : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(entry.get());
        if (!dock || !IsDockContainerInteractionVisible(dock)) continue;
        if (auto target = dock->WidgetDropTarget(desktopPoint))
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
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgetEngine_) return false;
    auto& widget = widgets_[index];
    const auto data = widgetEngine_->GetBarPresentation(id);
    const bool dock = snowdesktop::IsDockWidgetPosition(target.position);
    const bool mixed = target.position == snowdesktop::WidgetBarPosition::StatusMixed;
    if (!data || (dock ? !data->dock :
        mixed ? !data->statusContent : data->statusContent || data->statusGlyph.empty()) ||
        BarWidgetMonitors(dock).empty()) return false;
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
    widget.barPlacement.shortcut = !dock && data->statusShortcut;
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

bool DesktopApp::RemoveBarWidgetPlacement(const std::wstring& id, std::optional<POINT> desktopPoint)
{
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgets_[index].barPlacement.OnBar()) return false;
    auto& widget = widgets_[index];
    const bool restoreDesktop = widget.barPlacement.ReplacesDesktop();
    GridCell cell = widget.gridCell;
    if (desktopPoint)
    {
        const auto* page = GridPageFromPoint(*desktopPoint);
        if (!page) return false;
        cell = CellFromPoint(*desktopPoint);
        if (cell.pageId.empty()) return false;
    }
    const auto previous = widget.barPlacement;
    widget.barPlacement = {};
    if (widgetEngine_) widgetEngine_->SetWidgetBarVisible(id, false);
    if (restoreDesktop && !cell.pageId.empty())
    {
        if (!PlaceWidgetWithDisplacement(index, cell, widget.gridSpan, false))
        {
            widgets_[index].barPlacement = previous;
            if (widgetEngine_) widgetEngine_->SetWidgetBarVisible(id, true);
            return false;
        }
    }
    else
    {
        ApplyPageMapping();
        LayoutItems();
        RequestLayoutSave();
    }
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
    const bool dock = snowdesktop::IsDockWidgetPosition(placement.position);
    const int available = BarWidgetAvailableRoles(BarWidgetMonitors(dock));
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    constexpr UINT firstRole = 1, remove = 4, firstAction = 32;
    HMENU range = CreatePopupMenu();
    if (range)
    {
        for (UINT i = 0; i < 3; ++i)
        {
            const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(i));
            const auto flags = MF_STRING | ((placement.visibility & bit) ? MF_CHECKED : 0) |
                (snowdesktop::CanChangeBarItemMonitorVisibility(placement.visibility,
                    placement.visibility ^ bit, available) ? 0 : MF_GRAYED);
            AppendMenuW(range, flags, firstRole + i, _LW(kBarMonitorRoleLabels[i]));
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(range), _LW("settings.dock.monitor"));
    }
    const auto actions = widgetEngine_ ? widgetEngine_->GetContextMenu(id,
        screen.x - bounds.left, screen.y - bounds.top,
        dock ? "dock" : "statusBar", true, nullptr, MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST)) :
        std::vector<LuaWidgetMenuItem>{};
    std::vector<const LuaWidgetMenuItem*> commands;
    const auto append = [&](auto&& self, HMENU parent, const std::vector<LuaWidgetMenuItem>& entries) -> void {
        for (const auto& entry : entries)
        {
            if (entry.separator) { AppendMenuW(parent, MF_SEPARATOR, 0, nullptr); continue; }
            const auto label = Utf8ToWide(entry.label);
            const auto flags = (entry.enabled ? 0 : MF_GRAYED) | (entry.checked ? MF_CHECKED : 0);
            if (!entry.children.empty())
            {
                if (HMENU children = CreatePopupMenu())
                {
                    self(self, children, entry.children);
                    AppendMenuW(parent, MF_POPUP | flags, reinterpret_cast<UINT_PTR>(children), label.c_str());
                }
            }
            else
            {
                AppendMenuW(parent, MF_STRING | flags, firstAction + static_cast<UINT>(commands.size()), label.c_str());
                commands.push_back(&entry);
            }
        }
    };
    append(append, menu, actions);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, remove, _LW(placement.shortcut ? "app.lua_stack.remove_current" : "core.drag.release_move_desktop"));
    PrepareMenuIconsForPoint(screen);
    const UINT command = ShowModernMenu(menu, screen, owner, false);
    ClearMenuIcons();
    DestroyMenu(menu);
    const auto current = FindWidgetIndexById(id);
    if (current >= widgets_.size() || widgets_[current].barPlacement.position != placement.position) return;
    if (command >= firstRole && command < firstRole + 3)
    {
        auto& visibility = widgets_[current].barPlacement.visibility;
        const int value = visibility ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(command - firstRole));
        if (snowdesktop::CanChangeBarItemMonitorVisibility(visibility, value, BarWidgetAvailableRoles(BarWidgetMonitors(dock))))
        {
            visibility = value;
            RequestLayoutSave();
            RefreshBarWidgetPresentation();
        }
    }
    else if (command == remove) RemoveBarWidgetPlacement(id, {});
    else if (widgetEngine_ && command >= firstAction && command - firstAction < commands.size())
        widgetEngine_->InvokeMenu(id, *commands[command - firstAction]);
}

bool DesktopApp::RouteBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT screen,
    std::wstring_view hit, RECT bounds)
{
    if (message == WM_KEYDOWN && keys == VK_RETURN && !hit.empty() && widgetEngine_)
    {
        const std::wstring id(hit);
        const auto index = FindWidgetIndexById(id);
        if (index < widgets_.size() && snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position))
            return widgetEngine_->InvokeWidgetDockAction(id, MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST),
                screen.x - bounds.left, screen.y - bounds.top);
        RECT anchor{screen.x, bounds.top, screen.x + 1, bounds.bottom};
        OffsetRect(&anchor, -virtualLeft_, -virtualTop_);
        return widgetEngine_->OpenStatusBarWidgetPanel(id, anchor,
            MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), GetDpiForWindow(source));
    }
    if (message == WM_RBUTTONUP && !hit.empty())
    {
        ShowBarWidgetMenu(std::wstring(hit), source, screen, bounds);
        return true;
    }
    if (message == WM_LBUTTONDOWN && !hit.empty())
    {
        snowdesktop::private_pointer::SetPointerCapture(source);
        if (snowdesktop::private_pointer::Capture() != source) return false;
        barWidgetPointer_ = {std::wstring(hit), source, screen, false};
        return true;
    }
    if (barWidgetPointer_.id.empty() || barWidgetPointer_.window != source) return false;
    if (message == WM_MOUSEMOVE && (keys & MK_LBUTTON))
    {
        const auto& start = barWidgetPointer_.start;
        if (!barWidgetPointer_.dragging && (std::abs(start.x - screen.x) >= GetSystemMetrics(SM_CXDRAG) ||
            std::abs(start.y - screen.y) >= GetSystemMetrics(SM_CYDRAG)))
        {
            barWidgetPointer_.dragging = true;
            RefreshBarWidgetPresentation();
        }
        if (barWidgetPointer_.dragging)
        {
            const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
            barWidgetDrop_ = FindBarWidgetDropTarget(barWidgetPointer_.id, desktop);
            ShowDragHintWindow(desktop, barWidgetDrop_ ? _LW("core.drag.move_widget") : L"");
            if (statusBar_) statusBar_->SetWidgetDropMarker(barWidgetDrop_ ? barWidgetDrop_->marker : RECT{});
        }
        return true;
    }
    if (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED || message == WM_CANCELMODE)
    {
        const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
        const auto target = barWidgetPointer_.dragging && message == WM_LBUTTONUP
            ? FindBarWidgetDropTarget(barWidgetPointer_.id, desktop) : std::nullopt;
        const auto drag = std::exchange(barWidgetPointer_, {});
        barWidgetDrop_.reset();
        HideDragHintWindow();
        if (statusBar_) statusBar_->SetWidgetDropMarker({});
        if (snowdesktop::private_pointer::Capture() == source) snowdesktop::private_pointer::ReleasePointerCapture();
        if (drag.dragging)
        {
            if (message == WM_LBUTTONUP)
            {
                if (target) CommitBarWidgetDrop(drag.id, *target);
                else if (customDesktopVisible_ && !IsExternalDropWindowAt(desktop) &&
                    !IsPointOccludedByOpenPopup(desktop) && !(statusBar_ && statusBar_->ContainsPoint(screen)))
                    RemoveBarWidgetPlacement(drag.id, desktop);
            }
            RefreshBarWidgetPresentation();
        }
        else if (message == WM_LBUTTONUP && hit == drag.id && widgetEngine_)
        {
            const auto index = FindWidgetIndexById(drag.id);
            if (index < widgets_.size() && snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position))
                widgetEngine_->InvokeWidgetDockAction(drag.id, MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST),
                    screen.x - bounds.left, screen.y - bounds.top);
            else
            {
                if (widgetEngine_->InvokeWidgetStatusBarAction(drag.id,
                    MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST),
                    screen.x - bounds.left, screen.y - bounds.top))
                    return true;
                RECT anchor{screen.x, bounds.top, screen.x + 1, bounds.bottom};
                OffsetRect(&anchor, -virtualLeft_, -virtualTop_);
                widgetEngine_->OpenStatusBarWidgetPanel(drag.id, anchor,
                    MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), GetDpiForWindow(source));
            }
        }
        return true;
    }
    return false;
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
