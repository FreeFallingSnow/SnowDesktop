#include "app/app.h"
#include "persistent_dock_host.h"
#include "dock/dock_settings_rules.h"
#include "platform/runtime_module_policy.h"
#include "common/utils.h"
#include "dock/dock_appbar.h"
#include "dock/maximized_app_rules.h"
#include "dock/dock_work_area_reservation.h"
#include "system/status_bar/status_bar_appbar.h"
#include "system/status_bar/status_bar_monitor_visibility.h"
#include "widgets/lua_stack.h"
#include <algorithm>
#include <numeric>

// Dock container lookup, invalidation and work-area reservation.

void DesktopApp::RefreshBarMonitorRoles()
{
    barMonitorRoles_.clear();
    const auto order = BuildMonitorRenderOrder();
    for (size_t index = 0; index < order.size(); ++index)
    {
        RECT screen = gridPages_[order[index]].bounds;
        OffsetRect(&screen, virtualLeft_, virtualTop_);
        if (auto monitor = MonitorFromRect(&screen, MONITOR_DEFAULTTONULL))
            barMonitorRoles_.emplace(monitor, GetBarMonitorRole(index, order.size()));
    }
}

BarMonitorRole DesktopApp::BarRoleForMonitor(HMONITOR monitor) const
{
    const auto found = barMonitorRoles_.find(monitor);
    return found == barMonitorRoles_.end() ? BarMonitorRole::First : found->second;
}

DockMonitorLayout DesktopApp::DockLayoutForMonitor(HMONITOR monitor) const
{
    return dockSettings_.MonitorLayout(BarRoleForMonitor(monitor));
}

int DesktopApp::DockWindowEffectForMonitor(HMONITOR monitor) const
{
    return snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize)
        ? DockLayoutForMonitor(monitor).windowEffect : 0;
}

bool DesktopApp::HasDockWindowAnimation() const
{
    if (!snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize))
        return false;
    return std::ranges::any_of(containers_, [](const auto& container) {
        const auto* dock = dynamic_cast<const DockContainer*>(container.get());
        return dock && dock->MonitorLayout().windowEffect != 0;
    });
}

bool DesktopApp::HasDockLaunchAnimation() const
{
    return std::ranges::any_of(containers_, [](const auto& container) {
        const auto* dock = dynamic_cast<const DockContainer*>(container.get());
        return dock && dock->MonitorLayout().launchEffect != 0;
    });
}

DockContainer* DesktopApp::GetDockContainer() const
{
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get())) return dock;
    return nullptr;
}

DockContainer* DesktopApp::GetDockContainerAtPoint(POINT point) const
{
    for (const auto& container : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock) continue;
        if (!IsDockContainerInteractionVisible(dock))
            continue;
        if (dock->ContainsInteractivePoint(point)) return dock;
    }
    return nullptr;
}

void DesktopApp::InvalidateDockContainers()
{
    for (const auto& container : containers_)
    {
        if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
            dock->InvalidateSlots();
    }
}

bool DesktopApp::SynchronizeDockContainerAreas()
{
    const size_t dockContainerCount = static_cast<size_t>(std::count_if(
        containers_.begin(), containers_.end(), [](const auto& container) {
            return dynamic_cast<DockContainer*>(container.get()) != nullptr;
        }));
    if (dockContainerCount != dockAreas_.size())
        return false;

    size_t areaIndex = 0;
    for (const auto& container : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock) continue;
        dock->SetReservedArea(dockAreas_[areaIndex++]);
    }
    return true;
}

static RECT DockRefreshBounds(const DockContainer& dock, LONG virtualLeft, LONG virtualTop, bool widgetAxis)
{
    RECT bounds = dock.GetAnimationVisualBounds();
    MONITORINFO monitor{sizeof(monitor)};
    if (!widgetAxis || IsRectEmpty(&bounds) || !GetMonitorInfoW(dock.GetMonitor(), &monitor)) return bounds;
    // A change of length can move both ends. Clear the old and new extents within this Dock's band.
    OffsetRect(&monitor.rcMonitor, -virtualLeft, -virtualTop);
    if (dock.Position() == DockPosition::Top || dock.Position() == DockPosition::Bottom)
    {
        bounds.left = monitor.rcMonitor.left;
        bounds.right = monitor.rcMonitor.right;
    }
    else
    {
        bounds.top = monitor.rcMonitor.top;
        bounds.bottom = monitor.rcMonitor.bottom;
    }
    return bounds;
}

void DesktopApp::RefreshDockWidgetContent(const std::unordered_set<std::wstring>& changed)
{
    std::vector<const DesktopWidget*> updates;
    for (const auto& id : changed)
    {
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) continue;
        const auto& member = widgets_[index];
        const auto parent = snowdesktop::lua_stack::DockOwner(widgets_, member.id);
        const auto& widget = parent < widgets_.size() ? widgets_[parent] : member;
        if (!snowdesktop::IsDockWidgetPosition(widget.barPlacement.position)) continue;
        if (ResolveDockWidgetContent(widget) == &member) updates.push_back(&widget);
    }
    if (updates.empty()) return;

    const auto monitors = BarWidgetMonitors(true);
    if (monitors.empty()) return;
    const auto availableRoles = BarWidgetAvailableRoles(monitors);
    for (const auto& container : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock) continue;
        const auto monitor = dock->GetMonitor();
        if (std::ranges::find(monitors, monitor) == monitors.end()) continue;
        const auto roles = snowdesktop::MonitorRoleMask(BarRoleForMonitor(monitor), gridPages_.size());
        const bool merged = dock->IsMergedWithStatusBar();
        bool refresh = false;
        bool layoutChanged = false;
        RECT dirty{};
        for (const auto* widget : updates)
        {
            if (!barWidgetRevealHidden_ && !snowdesktop::ResolveBarItemMonitorVisibility(
                    widget->barPlacement.visibility, roles, availableRoles, monitor == monitors.front())) continue;
            refresh = true;
            if (merged) break;
            const auto damage = dock->MeasureWidgetRefreshDamage(*widget, true);
            layoutChanged |= damage.layoutChanged;
            UnionRect(&dirty, &dirty, &damage.bounds);
        }
        if (!refresh) continue;
        if (merged)
        {
            if (statusBar_) statusBar_->RefreshWidgets(true, monitor);
            continue;
        }
        if (layoutChanged) dock->InvalidateSlots();
        if (auto* host = FindPersistentDockHost(dock); host && host->active)
        {
            // Publish a resized slot even when it reflows inside the same HWND.
            if (layoutChanged) UpdateFloatingDockWindowBounds(*host, true, true);
            else if (host->hwnd && !IsRectEmpty(&dirty))
            {
                host->QueueWidgetPaint(dirty);
            }
        }
        else if (hwnd_)
        {
            if (layoutChanged) dirty = DockRefreshBounds(*dock, virtualLeft_, virtualTop_, true);
            if (!IsRectEmpty(&dirty)) InvalidateRect(hwnd_, &dirty, FALSE);
        }
    }
}

void DesktopApp::InvalidateDockRects(BOOL erase, bool immediate, bool widgetAxis)
{
    if (floatingDockHostActive_)
        InvalidatePersistentDockHosts(immediate);
    if (!hwnd_) return;
    for (const auto& container : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock ||
            IsDockHostedByPersistentHost(dock))
            continue;
        const RECT bounds = DockRefreshBounds(*dock, virtualLeft_, virtualTop_, widgetAxis);
        InvalidateRect(hwnd_, &bounds, erase);
    }
}

void DesktopApp::PrepareDockBackdropForDragTransition()
{
    // RemovePanel changes the helper HWND region and submits WinComp
    // immediately. Doing that before the first drag paint creates a frame in
    // which the Dock content still exists but its glass panel is already gone.
    // Reconcile every panel in the next paint instead: BeginFrame/EndFrame can
    // then replace the old hover geometry and new drag geometry atomically.
    desktopBackdropFullCollectionPending_ = true;
}

int DesktopApp::GetGridPageItemIconSize(const GridPage& page) const
{
    return GetPageItemVisualMetrics(page).iconSize;
}

GridPage DesktopApp::ResolveDockSizingPage(const GridPage& page) const
{
    if (!dockSettings_.lastMonitorUseHomeSize) return page;
    const auto order = BuildMonitorRenderOrder();
    if (order.empty() || order.back() >= gridPages_.size() ||
        gridPages_[order.back()].monitorId != page.monitorId || savedPageIds_.size() < order.size())
        return page;
    GridPage home = page;
    home.id = savedPageIds_[order.size() - 1];
    if (const auto found = savedPageColumns_.find(home.id); found != savedPageColumns_.end()) home.columns = found->second;
    if (const auto found = savedPageRows_.find(home.id); found != savedPageRows_.end()) home.rows = found->second;
    // Rebuild margins and gaps as well as icon pitch so every Dock metric
    // follows this display's first page when its current page changes.
    ApplyIconSpacingToPage(home);
    return home;
}

int DesktopApp::GetDockPageItemIconSize(const GridPage& page) const
{
    return GetGridPageItemIconSize(ResolveDockSizingPage(page));
}

int DesktopApp::GetDockPageEdgeMargin(const GridPage& page, bool vertical) const
{
    return ScaleDockEdgeDistance(
        GetComponentEdgeMargin(ResolveDockSizingPage(page), vertical),
        dockSettings_.edgeDistanceScale);
}

void DesktopApp::ApplyDockWorkAreaReservation()
{
    if (dockWorkAreaReservationApplied_)
    {
        for (const auto& [reserved, previousEdge] : dockReservedAreas_)
            for (auto& page : gridPages_)
            {
                RECT overlap{};
                if (!IntersectRect(&overlap, &reserved, &page.bounds)) continue;
                page.workArea = snowdesktop::RestoreAppBarWorkArea(page.workArea, reserved, previousEdge);
                break;
            }
    }

    dockAreas_.clear();
    dockAreaTargets_.clear();
    dockReservedAreas_.clear();
    dockWorkAreaReservationApplied_ = false;
    SyncStatusBarWhenDesktopReady();
    // Undoing a previous Dock reservation can expand a cached page past the
    // Shell AppBar edge. Reapply the registered strip before placing any
    // separate/island Dock, including the asynchronous merged-to-island turn.
    if (statusBar_)
        for (auto& page : gridPages_)
        {
            RECT screen = page.bounds; OffsetRect(&screen, virtualLeft_, virtualTop_);
            RECT work = page.workArea; OffsetRect(&work, virtualLeft_, virtualTop_);
            work = statusBar_->AvailableWorkArea(MonitorFromRect(&screen, MONITOR_DEFAULTTONULL), work);
            OffsetRect(&work, -virtualLeft_, -virtualTop_); page.workArea = work;
        }
    if (!generalSettings_.dockEnabled || gridPages_.empty())
    {
        if (dockAppBars_) dockAppBars_->Configure({});
        return;
    }
    std::vector<snowdesktop::DockAppBarReservation> registrations;

    std::vector<size_t> targetPages = BuildMonitorRenderOrder();
    if (targetPages.empty())
    {
        targetPages.resize(gridPages_.size());
        std::iota(targetPages.begin(), targetPages.end(), size_t{ 0 });
    }
    for (size_t index = 0; index < targetPages.size(); ++index)
    {
        const auto role = GetBarMonitorRole(index, targetPages.size());
        if (!BarMonitorVisible(dockSettings_.monitorScope, dockSettings_.monitorVisibility, role, targetPages.size()))
            continue;
        const auto pageIndex = targetPages[index];
        if (pageIndex >= gridPages_.size()) continue;
        GridPage& targetPage = gridPages_[pageIndex];
        RECT screen = targetPage.bounds;
        OffsetRect(&screen, virtualLeft_, virtualTop_);
        const auto dockMonitor = MonitorFromRect(&screen, MONITOR_DEFAULTTONULL);
        const auto addArea = [&](const RECT& area) {
            dockAreas_.push_back(area);
            dockAreaTargets_.emplace_back(dockMonitor, pageIndex);
        };
        const auto layout = DockLayoutForMonitor(dockMonitor);
        const UINT edge = layout.position == DockPosition::Left ? ABE_LEFT :
            layout.position == DockPosition::Right ? ABE_RIGHT :
            layout.position == DockPosition::Top ? ABE_TOP : ABE_BOTTOM;
        const bool vertical = edge == ABE_LEFT || edge == ABE_RIGHT;
        if (statusBar_)
        {
            if (auto merged = statusBar_->MergedDockArea(dockMonitor))
            {
                OffsetRect(&*merged, -virtualLeft_, -virtualTop_);
                addArea(*merged);
                // rcWork already excludes this system-approved AppBar. Do not
                // reserve the same strip again for the Dock or desktop grid.
                ApplyIconSpacingToPage(targetPage);
                continue;
            }
        }
        const RECT originalWorkArea = targetPage.workArea;
        const int width = std::max(1, static_cast<int>(
            originalWorkArea.right - originalWorkArea.left));
        const int height = std::max(1, static_cast<int>(
            originalWorkArea.bottom - originalWorkArea.top));
        const int edgeExtent = vertical ? width : height;
        auto reserveEdge = [&](GridPage& page, int reserved, RECT* dockArea) {
            page.workArea = originalWorkArea;
            RECT area{};
            switch (layout.position)
            {
            case DockPosition::Top:
                area = RECT{ originalWorkArea.left, originalWorkArea.top,
                    originalWorkArea.right, originalWorkArea.top + reserved };
                page.workArea.top = area.bottom;
                break;
            case DockPosition::Left:
                area = RECT{ originalWorkArea.left, originalWorkArea.top,
                    originalWorkArea.left + reserved, originalWorkArea.bottom };
                page.workArea.left = area.right;
                break;
            case DockPosition::Right:
                area = RECT{ originalWorkArea.right - reserved, originalWorkArea.top,
                    originalWorkArea.right, originalWorkArea.bottom };
                page.workArea.right = area.left;
                break;
            case DockPosition::Bottom:
            default:
                area = RECT{ originalWorkArea.left, originalWorkArea.bottom - reserved,
                    originalWorkArea.right, originalWorkArea.bottom };
                page.workArea.bottom = area.top;
                break;
            }
            if (dockArea) *dockArea = area;
        };

        // Match each Dock copy to the icon grid of its own display. This also
        // keeps mixed-resolution monitors from inheriting another screen's size.
        const snowdesktop::dock_work_area_reservation::Inputs reservationInputs{
            targetPage, ResolveDockSizingPage(targetPage), layout,
            iconSpacingScale_, itemFontSizeCu_, itemIconSizeScale_, edgeExtent};
        static thread_local snowdesktop::dock_work_area_reservation::Cache reservationCache;
        const int bestReserved = reservationCache.Resolve(reservationInputs, [&](int reserved) {
            GridPage candidate = targetPage;
            reserveEdge(candidate, reserved, nullptr);
            ApplyIconSpacingToPage(candidate);
            const int componentMargin = GetDockPageEdgeMargin(
                candidate, vertical);
            const float dockScale = ClampDockScale(layout.thicknessScale);
            const int scaledIconSize = std::max(1, static_cast<int>(std::round(
                GetDockPageItemIconSize(candidate) * dockScale)));
            const int scaledSpacing = std::max(1, static_cast<int>(std::round(
                kDockSpacing * dockScale)));
            const int edgeDistance = componentMargin;
            const int innerGap = 0;
            const int panelThickness = scaledIconSize + scaledSpacing * 2;
            return layout.edgeAttached
                ? panelThickness + innerGap
                : panelThickness + edgeDistance + innerGap;
        });

        // Recompute current geometry below even on a cache hit. Shell approval
        // and status-bar merging remain live and cannot restore a cached page.
        RECT dockArea{};
        reserveEdge(targetPage, bestReserved, &dockArea);
        if (layout.reserveScreenSpace && !layout.showOnlyWhenSummoned && dockMonitor &&
            !(statusBar_ && statusBar_->MergesDock(dockMonitor)))
        {
            if (!dockAppBars_)
                dockAppBars_ = std::make_unique<snowdesktop::DockAppBars>([this](HMONITOR registeredMonitor) {
                    if (registeredMonitor)
                    {
                        for (const auto& host : persistentDockHosts_)
                            if (host && host->monitor == registeredMonitor)
                                host->reservedLayerRestackPending = true;
                        ScheduleReservedLayerCheck();
                    }
                    ScheduleDisplayTopologyRefresh();
                    if (hwnd_ && dockSettings_.blurReservedSpace)
                        InvalidateRect(hwnd_, nullptr, FALSE);
                }, [this](HMONITOR monitor) {
                    const auto found = observedMonitorWindows_.find(monitor);
                    return found != observedMonitorWindows_.end() && snowdesktop::MatchesMaximizedApplication(
                        found->second.maximizedProcess, dockSettings_.maximizedAppExceptions);
                });
            snowdesktop::DockAppBarReservation request{dockMonitor, screen, edge, bestReserved};
            registrations.push_back(request);
            if (auto approved = dockAppBars_->Approved(request))
            {
                dockArea = *approved;
                OffsetRect(&dockArea, -virtualLeft_, -virtualTop_);
                targetPage.workArea = snowdesktop::ConstrainStatusBarWorkArea(originalWorkArea, dockArea, edge);
            }
        }
        ApplyIconSpacingToPage(targetPage);
        if (!IsRectEmptyRect(dockArea)) addArea(dockArea);
        if (snowdesktop::dock_settings_rules::ShouldReserveDesktopWorkArea(
            layout.showOnlyWhenSummoned, layout.allowDesktopContentOverlap))
        {
            const RECT removed = snowdesktop::AppBarReservedWorkArea(originalWorkArea, targetPage.workArea, edge);
            if (!IsRectEmpty(&removed)) dockReservedAreas_.emplace_back(removed, edge);
        }
        else
        {
            targetPage.workArea = originalWorkArea;
            ApplyIconSpacingToPage(targetPage);
        }
    }
    dockWorkAreaReservationApplied_ =
        !dockReservedAreas_.empty();
    if (dockAppBars_) dockAppBars_->Configure(registrations);
}
