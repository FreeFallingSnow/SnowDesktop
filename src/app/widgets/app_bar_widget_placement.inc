#include "app/widgets/bar_readout_settings.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "widget/settings/widget_settings_service.h"
#include "app/widgets/system_readout_placements.h"
#include "app/menus/bar_monitor_visibility_menu.h"
#include "dock/dock_widget_regions.h"
#include "layout/grid_occupancy.h"
#include "core/dock.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "diagnostics/performance_trace.h"
#include "system/status_bar/status_bar.h"
#include "system/status_bar/status_bar_view.h"
#include "ui/preview/component_preview.h"
#include "system/status_bar/status_bar_monitor_visibility.h"
#include "system/status_bar/status_bar_widgets.h"
#include "lua_stack_switch_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/modern_menu.h"
#include "ui/input/private_pointer.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"
#include "widgets/lua_stack.h"
#include "layout/grid_occupancy.h"

bool DesktopApp::IsBarWidgetPlacementDrag(bool& dockEligibilityConfirmed) const
{
    dockEligibilityConfirmed = false;
    if (barWidgetPointer_.dragging) return true;
    if (widgetAction_ != WidgetAction::Move || mouseDownWidgetIndex_ >= widgets_.size() || !widgetEngine_)
        return false;
    const auto& widget = widgets_[mouseDownWidgetIndex_];
    if (widget.HasCollectionRenderer() || widget.collectionRenderer) return false;
    if (widget.type == DesktopWidgetType::LuaStack)
    {
        snowdesktop::performance::Scope check("input", "widget.stack.dock_support");
        // A loaded top card can offer a lane even if another member rules out the stack.
        const auto active = snowdesktop::lua_stack::Active(widgets_, mouseDownWidgetIndex_);
        if (active < widgets_.size() && !snowdesktop::lua_stack::IsStorageMember(widgets_[active]) &&
            widgetEngine_->GetBarPresentation(widgets_[active].id)) return true;
        dockEligibilityConfirmed = CanDockLuaWidget(widget);
        return dockEligibilityConfirmed;
    }
    return widgetEngine_->GetBarPresentation(widget.id).has_value();
}

bool DesktopApp::CanDockLuaWidget(const DesktopWidget& widget) const
{
    if (!widgetEngine_ || snowdesktop::lua_stack::IsStorageMember(widget) ||
        snowdesktop::lua_stack::StorageMember(widgets_, widget) < widgets_.size()) return false;
    const auto supportsDock = [this](const std::wstring& id) {
        auto presentation = widgetEngine_->GetBarPresentation(id);
        if (!presentation)
        {
            // No bar declaration on an existing VM is a negative answer,
            // not a reason to resolve the package again on every mouse move.
            // A reload replaces the instance, so the next sample sees it.
            if (widgetAction_ == WidgetAction::Move &&
                snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), id))
                return false;
            const auto index = FindWidgetIndexById(id);
            if (index >= widgets_.size() || !widgetEngine_->EnsureWidgetLoaded(id, widgets_[index].packageId))
                return false;
            presentation = widgetEngine_->GetBarPresentation(id);
        }
        return presentation && presentation->dock;
    };
    if (widget.type == DesktopWidgetType::LuaScript) return supportsDock(widget.id);
    return widget.type == DesktopWidgetType::LuaStack &&
        (widget.childWidgetIds.size() >= 2 || (!widget.childWidgetIds.empty() &&
            snowdesktop::IsDockWidgetPosition(widget.barPlacement.position))) &&
        std::ranges::all_of(widget.childWidgetIds, supportsDock);
}

bool DesktopApp::CanCombineDockWidgets(const std::wstring& sourceId, const std::wstring& targetId,
    const snowdesktop::lua_stack::MemberDrag* memberDrag) const
{
    const auto moving = FindWidgetIndexById(sourceId);
    const auto source = memberDrag ? memberDrag->OwnerIndex(widgets_) : moving;
    const auto target = FindWidgetIndexById(targetId);
    return moving < widgets_.size() && source < widgets_.size() && target < widgets_.size() &&
        (!memberDrag || memberDrag->MemberIndex(widgets_) == moving) &&
        snowdesktop::IsDockWidgetPosition(widgets_[target].barPlacement.position) &&
        snowdesktop::lua_stack::CanCombine(widgets_, source, target, false, memberDrag, true) &&
        CanDockLuaWidget(widgets_[moving]) && CanDockLuaWidget(widgets_[target]);
}

void DesktopApp::CollectStatusOrderEntries(const DesktopWidget& widget, std::vector<std::wstring>& entries) const
{
    for (const auto& id : snowdesktop::lua_stack::Members(widget))
    {
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) continue;
        const auto& placement = widgets_[index].barPlacement;
        if (placement.OnStatus() && !snowdesktop::IsDockWidgetPosition(widget.barPlacement.position))
            entries.push_back(id);
    }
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
            if (barWidgetPointer_.dragging && (snowdesktop::private_pointer::AsyncKeyState(VK_ESCAPE) & 0x8000))
            {
                // The floating Dock does not take keyboard focus during a drag.
                const HWND capture = barWidgetPointer_.window;
                RouteBarWidgetPointer(capture, WM_CANCELMODE, 0, barWidgetPointer_.lastPoint, {}, {});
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
    bool memberChanged = false;
    if (barWidgetPointer_.dragging)
    {
        if (!WantsLuaStackMemberDrag())
        {
            if (barWidgetPointer_.Member())
            {
                SetBarWidgetDesktopDropPreview({});
                barWidgetPointer_.memberDrag.Reset();
                memberChanged = true;
            }
        }
        else if (!barWidgetPointer_.Member())
        {
            const auto index = FindWidgetIndexById(barWidgetPointer_.id);
            snowdesktop::lua_stack::MemberDrag candidate;
            if (index < widgets_.size() && snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position) &&
                candidate.Begin(widgets_, index))
            {
                const auto member = candidate.MemberIndex(widgets_);
                if (member < widgets_.size() && widgets_[member].id == barWidgetPointer_.contentId)
                {
                    SetBarWidgetDesktopDropPreview({});
                    barWidgetPointer_.memberDrag = std::move(candidate);
                    memberChanged = true;
                }
            }
        }
    }
    const bool reveal = (snowdesktop::private_pointer::AsyncKeyState(VK_SPACE) & 0x8000) != 0;
    if (reveal == barWidgetRevealHidden_) return memberChanged;
    barWidgetRevealHidden_ = reveal;
    RefreshBarWidgetPresentation();
    return true;
}

bool DesktopApp::StopBarWidgetRevealTracking()
{
    if (const auto token = std::exchange(barWidgetRevealTracker_, 0)) uiAnimationScheduler_.Cancel(token);
    if (barWidgetDropGuides_) SetBarWidgetDropTarget({});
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
        if (!placement.OnBar() || snowdesktop::IsDockWidgetPosition(placement.position) != dock ||
            (dock && placement.shortcut && snowdesktop::lua_stack::DockOwner(widgets_, widget.id) < widgets_.size()) ||
            (!preview && !snowdesktop::ResolveBarItemMonitorVisibility(
                placement.visibility, roles, availableRoles, monitor == available.front()))) continue;
        // Disconnecting a monitor or hiding its bar can project previously
        // disjoint choices onto the same strip. Preserve both layout records.
        const auto* active = dock ? ResolveDockWidgetContent(widget) : &widget;
        if (!preview && active && !active->barPlacement.choice.empty())
        {
            const auto duplicate = std::ranges::find_if(result, [&](const auto* other) {
                const auto* content = dock ? ResolveDockWidgetContent(*other) : other;
                return content && content->packageId == active->packageId &&
                    content->barPlacement.choice == active->barPlacement.choice;
            });
            if (duplicate != result.end())
            {
                const auto priority = [&](int mask) {
                    if (mask & BarMonitorRoleBit(BarRoleForMonitor(monitor))) return 2;
                    return mask & roles ? 1 : 0;
                };
                if (priority(placement.visibility) > priority((*duplicate)->barPlacement.visibility))
                    *duplicate = &widget;
                continue;
            }
        }
        result.push_back(&widget);
    }
    std::stable_sort(result.begin(), result.end(), [](const auto* left, const auto* right) {
        return left->barPlacement.order < right->barPlacement.order;
    });
    return result;
}

const DesktopWidget* DesktopApp::ResolveDockWidgetContent(const DesktopWidget& widget) const
{
    const auto& retained = barWidgetPointer_.retainedStackMemberId;
    if (retained && !retained->empty() && widget.id == barWidgetPointer_.id &&
        widget.type == DesktopWidgetType::LuaStack &&
        std::ranges::find(widget.childWidgetIds, *retained) != widget.childWidgetIds.end())
    {
        const auto index = FindWidgetIndexById(*retained);
        if (index < widgets_.size()) return &widgets_[index];
    }
    return ResolveLuaWidgetContent(&widget);
}

int DesktopApp::MeasureDockWidgetLength(const DesktopWidget& widget, HMONITOR monitor,
    int thickness, unsigned dpi, bool vertical) const
{
    const auto* active = ResolveDockWidgetContent(widget);
    if (!widgetEngine_ || !active || thickness <= 0) return 0;
    if (widgetEngine_->SupportsSystemReadout(active->id, active->barPlacement.choice))
        return snowdesktop::DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), active->barPlacement.choice,
            generalSettings_.statusBar, snowdesktop::bar_readouts::Presentation(*widgetEngine_, active->id, active->barPlacement.choice, BarRoleForMonitor(monitor), true), dpi, thickness, nullptr, {}, {}, vertical);
    const int length = widgetEngine_->MeasureWidgetDock(active->id, monitor, dpi, thickness, vertical);
    if (length > 0) return length;
    const auto state = widgetEngine_->GetWidgetHostState(active->id, active->packageId);
    if (!snowdesktop::widget_runtime::ShowsHostPlaceholder(state.kind)) return 0;
    const int scaledDpi = static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI);
    const int labelWidth = MulDiv(104, scaledDpi, USER_DEFAULT_SCREEN_DPI);
    return vertical ? thickness : std::max(thickness, labelWidth);
}

std::vector<snowdesktop::DockWidgetItem> DesktopApp::GetDockWidgetItems(
    HMONITOR monitor, int thickness, unsigned dpi, bool vertical) const
{
    std::vector<snowdesktop::DockWidgetItem> result;
    if (!widgetEngine_) return result;
    for (const auto* widget : GetBarWidgets(monitor, true))
    {
        const int length = MeasureDockWidgetLength(*widget, monitor, thickness, dpi, vertical);
        if (length > 0) result.push_back({widget->id,
            snowdesktop::IsTrailingWidgetPosition(widget->barPlacement.position), length, false});
    }
    return result;
}

void DesktopApp::DrawDockWidgetItem(ID2D1DeviceContext* context, const snowdesktop::DockWidgetItem& item,
    RECT bounds, HMONITOR monitor, unsigned dpi, bool vertical)
{
    if (gameMode_.dockMasked) return;
    const auto index = FindWidgetIndexById(item.id);
    if (!widgetEngine_ || index >= widgets_.size()) return;
    const auto* active = ResolveDockWidgetContent(widgets_[index]);
    if (!active) return;
    const int theme = CurrentDockAppearance(monitor).contentTheme;
    if (widgetEngine_->SupportsSystemReadout(active->id, active->barPlacement.choice))
    {
        const auto color = snowdesktop::NativeTooltipHighContrast()
            ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOWTEXT) : D2D1::ColorF(theme == 1 ? 0x202020 : 0xf4f4f4);
        snowdesktop::DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), active->barPlacement.choice,
            generalSettings_.statusBar, snowdesktop::bar_readouts::Presentation(*widgetEngine_, active->id, active->barPlacement.choice, BarRoleForMonitor(monitor), true), dpi,
            bounds.bottom - bounds.top, context, bounds, color, vertical);
        return;
    }
    if (widgetEngine_->RenderWidgetDock(active->id, context, bounds, monitor, dpi, vertical, theme))
        return;

    // A Lua render may have changed the layout before reporting failure.
    const auto current = FindWidgetIndexById(item.id);
    active = current < widgets_.size() ? ResolveDockWidgetContent(widgets_[current]) : nullptr;
    if (!active) return;
    const auto state = widgetEngine_->GetWidgetHostState(active->id, active->packageId);
    if (!snowdesktop::widget_runtime::ShowsHostPlaceholder(state.kind)) return;
    const auto copy = snowdesktop::widget_runtime::WidgetHostPlaceholderTextFor(state.kind, state.imageQuota);
    const float scale = static_cast<float>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI;
    const auto color = snowdesktop::NativeTooltipHighContrast()
        ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOWTEXT)
        : D2D1::ColorF(theme == 1 ? 0x202020 : 0xf4f4f4);
    const LONG padding = MulDiv(4, static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI), USER_DEFAULT_SCREEN_DPI);
    if (bounds.right - bounds.left > padding * 2)
    {
        bounds.left += padding;
        bounds.right -= padding;
    }
    DrawD2DTextEllipsis(context, vertical ? L"!" : _LW(copy.title), bounds,
        GetCollectionPopupTextFormat(scale, false), color,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
}

namespace
{
snowdesktop::StatusBarAction ReadoutAction(const std::string& key)
{
    using Action = snowdesktop::StatusBarAction;
    if (key == "cpu") return Action::Cpu;
    if (key == "gpu") return Action::Gpu;
    if (key == "memory") return Action::Memory;
    if (key == "processorPower") return Action::ProcessorPower;
    if (key == "traffic") return Action::Traffic;
    if (key == "diskIo") return Action::DiskIo;
    return Action::None;
}

bool UseStatusReadout(WidgetEngine& engine, const DesktopWidget& widget)
{
    const auto& key = widget.barPlacement.choice;
    return engine.SupportsSystemReadout(widget.id, key);
}
}

std::vector<snowdesktop::StatusBarWidgetItem> DesktopApp::GetStatusBarWidgetItems(
    HMONITOR monitor, bool merged, UINT dpi, int height)
{
    std::vector<snowdesktop::StatusBarWidgetItem> result;
    if (!widgetEngine_) return result;
    const auto tooltip = [this, monitor](std::wstring id, bool dock, std::wstring stackId = {}) {
        return [this, id = std::move(id), monitor, dock, stackId = std::move(stackId)]
            (LONG x, LONG y) -> std::optional<snowdesktop::StatusBarWidgetTooltip> {
            snowdesktop::StatusBarWidgetTooltip tip;
            if (!widgetEngine_ || !widgetEngine_->GetBarInteractionTooltip(id, monitor, dock,
                x, y, tip.key, tip.title, tip.text)) return {};
            if (!stackId.empty())
            {
                tip.stackIndicator = DockStackIndicatorBounds(stackId, monitor);
                if (!IsRectEmpty(&tip.stackIndicator))
                    OffsetRect(&tip.stackIndicator, virtualLeft_, virtualTop_);
                tip.onPanelPlaced = [this, stackId](RECT bounds) {
                    AvoidDockStackTooltip(stackId, bounds);
                };
            }
            return tip;
        };
    };
    const auto appendUnavailable = [&](const DesktopWidget& widget, const DesktopWidget& active,
                                      int length, bool dock) {
        const auto state = widgetEngine_->GetWidgetHostState(active.id, active.packageId);
        if (!snowdesktop::widget_runtime::ShowsHostPlaceholder(state.kind)) return;
        const auto copy = snowdesktop::widget_runtime::WidgetHostPlaceholderTextFor(state.kind, state.imageQuota);
        auto name = active.title.empty() ? WidgetEngine::GetWidgetDisplayName(active.packageId) : active.title;
        const std::wstring reason(_LW(copy.title));
        if (name.empty()) name = reason;
        const auto message = reason + L"\n" + _LW(copy.message);
        snowdesktop::StatusBarWidgetItem item{widget.id, name,
            dock ? L"" : snowdesktop::status_bar_glyphs::kUnknown,
            widget.barPlacement.position, length, {},
            1 + static_cast<std::uint64_t>(state.kind), {}};
        item.tooltip = [name = std::move(name), message](LONG, LONG) -> std::optional<snowdesktop::StatusBarWidgetTooltip> {
            return snowdesktop::StatusBarWidgetTooltip{"unavailable", name, message, {}};
        };
        if (dock)
        {
            item.render = [this, id = widget.id, monitor, dpi](ID2D1DeviceContext* context, RECT bounds) {
                DrawDockWidgetItem(context, snowdesktop::DockWidgetItem{id}, bounds, monitor, dpi, false);
            };
        }
        result.push_back(std::move(item));
    };
    for (const auto* widget : GetBarWidgets(monitor, false))
    {
        const auto data = widgetEngine_->GetBarPresentation(widget->id);
        if (!data || (!data->statusContent && data->statusGlyph.empty()))
        {
            appendUnavailable(*widget, *widget, 0, false);
            continue;
        }
        const bool systemReadout = data->statusContent && UseStatusReadout(*widgetEngine_, *widget);
        const int length = systemReadout ? 1 :
            data->statusContent ? widgetEngine_->MeasureWidgetStatusBar(widget->id, monitor, dpi, height, merged) : 0;
        if (data->statusContent && length <= 0) continue;
        const auto position = data->statusContent ? snowdesktop::WidgetBarPosition::StatusMixed :
            widget->barPlacement.position == snowdesktop::WidgetBarPosition::StatusMixed ?
                snowdesktop::WidgetBarPosition::StatusLeading : widget->barPlacement.position;
        snowdesktop::StatusBarWidgetItem item{widget->id, data->title, data->statusGlyph, position, length,
            {}, data->statusRevision, tooltip(widget->id, false)};
        if (systemReadout)
        {
            item.systemReadout = widget->barPlacement.choice;
            if (const auto* metric = snowdesktop::StatusBarMetricForKey(item.systemReadout))
                item.systemReadoutMode = static_cast<int>(snowdesktop::bar_readouts::Mode(
                    *widgetEngine_, widget->id, *metric->readout, BarRoleForMonitor(monitor), false));
        }
        item.render = [this, id = widget->id, monitor, dpi, merged](ID2D1DeviceContext* context, RECT bounds) {
            if (widgetEngine_ && statusBar_)
                widgetEngine_->RenderWidgetStatusBar(id, context, bounds, monitor, dpi,
                    statusBar_->AppearanceForMonitor(monitor).contentTheme, merged);
        };
        result.push_back(std::move(item));
    }
    if (merged)
        for (const auto* widget : GetBarWidgets(monitor, true))
        {
            const auto* active = ResolveDockWidgetContent(*widget);
            if (!active) continue;
            const int length = UseStatusReadout(*widgetEngine_, *active) ? 1 :
                MeasureDockWidgetLength(*widget, monitor, height, dpi, false);
            if (length <= 0) continue;
            const auto data = widgetEngine_->GetBarPresentation(active->id);
            if (!data || !data->dock)
            {
                appendUnavailable(*widget, *active, length, true);
                continue;
            }
            result.push_back({widget->id, data->title, {}, widget->barPlacement.position, length,
                [this, id = active->id, monitor, dpi](ID2D1DeviceContext* context, RECT bounds) {
                    if (widgetEngine_) widgetEngine_->RenderWidgetDock(id, context, bounds, monitor, dpi, false,
                        CurrentDockAppearance(monitor).contentTheme);
                }, data->dockRevision, tooltip(active->id, true,
                    widget->type == DesktopWidgetType::LuaStack ? widget->id : std::wstring{})});
            if (UseStatusReadout(*widgetEngine_, *active))
            {
                result.back().systemReadout = active->barPlacement.choice;
                if (const auto* metric = snowdesktop::StatusBarMetricForKey(result.back().systemReadout))
                    result.back().systemReadoutMode = static_cast<int>(snowdesktop::bar_readouts::Mode(
                        *widgetEngine_, active->id, *metric->readout, BarRoleForMonitor(monitor), true));
            }
        }
    return result;
}

void DesktopApp::RefreshBarWidgetPresentation()
{
    InvalidateDockContainers();
    UpdateFloatingDockWindowBounds(false);
    InvalidateDockRects(FALSE, false, true);
    if (statusBar_) statusBar_->RefreshWidgets();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::QueueBarWidgetRefresh(const std::wstring& id, bool dock)
{
    if (dock && gameMode_.dockMasked) return;
    (dock ? dockWidgetRefreshPending_ : statusBarRefreshPending_).insert(id);
    if (barWidgetRefreshScheduled_) return;
    barWidgetRefreshScheduled_ = true;
    uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
        barWidgetRefreshScheduled_ = false;
        const auto statusChanged = std::exchange(statusBarRefreshPending_, {});
        const auto dockChanged = std::exchange(dockWidgetRefreshPending_, {});
        if (exitRequested_) return;
        if (!dockChanged.empty()) RefreshDockWidgetContent(dockChanged);
        if (statusChanged.empty() || !statusBar_) return;
        for (const auto monitor : BarWidgetMonitors(false))
            if (std::ranges::any_of(GetBarWidgets(monitor, false), [&](const auto* widget) {
                    return statusChanged.contains(widget->id);
                })) statusBar_->RefreshWidgets(false, monitor);
    });
}

std::optional<snowdesktop::DockWidgetInsertionPreview> DesktopApp::GetDockWidgetInsertionPreview(HMONITOR monitor) const
{
    if (!barWidgetDrop_ || barWidgetDrop_->dockMonitor != monitor || !monitor ||
        barWidgetDrop_->requestedExtent <= 0 || !barWidgetDrop_->stackTarget.empty()) return {};
    const auto& target = *barWidgetDrop_;
    return snowdesktop::DockWidgetInsertionPreview{target.draggedId, target.neighbor,
        snowdesktop::IsTrailingWidgetPosition(target.position), target.index, target.afterNeighbor,
        static_cast<int>(target.requestedExtent)};
}

RECT DesktopApp::BarWidgetDropMarker() const
{
    if (!barWidgetDrop_ || !barWidgetDrop_->dockMonitor) return {};
    RECT marker = barWidgetDrop_->marker;
    OffsetRect(&marker, -virtualLeft_, -virtualTop_);
    return marker;
}

void DesktopApp::SetBarWidgetDropTarget(std::optional<snowdesktop::BarWidgetDropTarget> target,
    snowdesktop::BarWidgetDropCapabilities guides)
{
    if (target) guides = {};
    const bool sameGuides = guides == barWidgetDropGuides_;
    if (sameGuides && !barWidgetDrop_ && !target) return;
    if (sameGuides && barWidgetDrop_ && target)
    {
        const auto& previous = *barWidgetDrop_;
        const auto& next = *target;
        if (previous.position == next.position && previous.index == next.index &&
            previous.neighbor == next.neighbor && previous.afterNeighbor == next.afterNeighbor &&
            previous.mixedNeighbor == next.mixedNeighbor && previous.leftNeighbor == next.leftNeighbor &&
            previous.afterAppName == next.afterAppName &&
            previous.stackTarget == next.stackTarget && previous.memberOwnerId == next.memberOwnerId &&
            previous.wholeStack == next.wholeStack &&
            static_cast<bool>(previous.renderMapping) == static_cast<bool>(next.renderMapping) &&
            previous.statusMonitor == next.statusMonitor && previous.dockMonitor == next.dockMonitor &&
            previous.choice == next.choice && previous.draggedId == next.draggedId && previous.requestedExtent == next.requestedExtent &&
            EqualRect(&previous.marker, &next.marker)) return;
    }
    const bool dockGuidesChanged = barWidgetDropGuides_.dock != guides.dock ||
        barWidgetDropGuides_.dockWholeStack != guides.dockWholeStack;
    const bool dockTargetChanged = (barWidgetDrop_ && barWidgetDrop_->dockMonitor) || (target && target->dockMonitor);
    const auto invalidateEmbeddedDock = [this](const auto& placement) {
        if (!hwnd_ || !placement || !placement->dockMonitor) return;
        for (const auto& container : containers_)
        {
            const auto* dock = dynamic_cast<const DockContainer*>(container.get());
            if (!dock || dock->GetMonitor() != placement->dockMonitor || IsDockHostedByPersistentHost(dock)) continue;
            RECT damage = dock->GetAnimationVisualBounds();
            if (!IsRectEmpty(&damage)) InvalidateRect(hwnd_, &damage, FALSE);
        }
    };
    invalidateEmbeddedDock(barWidgetDrop_);
    barWidgetDropGuides_ = guides;
    barWidgetDrop_ = std::move(target);
    if (dockGuidesChanged && !dockTargetChanged)
    {
        UpdateFloatingDockWindowBounds(false);
        InvalidateDockRects(FALSE, false, true);
    }
    if (dockTargetChanged)
    {
        InvalidateDockContainers();
        if (barWidgetDrop_) UpdateFloatingDockWindowBounds(false);
        else uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
            if (!exitRequested_) UpdateFloatingDockWindowBounds(false);
        });
        InvalidateFloatingDockWindow(false);
    }
    invalidateEmbeddedDock(barWidgetDrop_);
    if (statusBar_)
    {
        const auto* statusTarget = barWidgetDrop_ && barWidgetDrop_->statusMonitor ? &*barWidgetDrop_ : nullptr;
        statusBar_->SetWidgetDropPreview(statusTarget,
            statusTarget ? std::wstring_view(statusTarget->draggedId) : std::wstring_view{}, guides);
    }
}

std::optional<std::string> DesktopApp::AvailableBarChoice(const DesktopWidget& widget,
    bool dock, int visibility, std::string_view requested) const
{
    const auto choices = widgetEngine_->BarChoices(widget.id);
    if (choices.empty()) return std::string{};
    const auto monitors = BarWidgetMonitors(dock);
    const int available = BarWidgetAvailableRoles(monitors);
    const auto overlaps = [&](int other) {
        for (const auto monitor : monitors)
        {
            const int roles = snowdesktop::MonitorRoleMask(BarRoleForMonitor(monitor), gridPages_.size());
            const bool first = monitor == monitors.front();
            if (snowdesktop::ResolveBarItemMonitorVisibility(visibility, roles, available, first) &&
                snowdesktop::ResolveBarItemMonitorVisibility(other, roles, available, first)) return true;
        }
        return false;
    };
    const auto free = [&](const std::string& key) {
        for (const auto& other : widgets_)
        {
            if (other.id == widget.id || other.packageId != widget.packageId) continue;
            const auto& placement = snowdesktop::lua_stack::Placement(widgets_, other);
            if (!placement.OnBar() || snowdesktop::IsDockWidgetPosition(placement.position) != dock) continue;
            const auto& choice = other.barPlacement.choice;
            if ((choice.empty() ? choices.front() : choice) == key && overlaps(placement.visibility)) return false;
        }
        return true;
    };
    if (!requested.empty())
    {
        const auto it = std::ranges::find(choices, requested);
        return it != choices.end() && free(*it) ? std::optional<std::string>(*it) : std::nullopt;
    }
    const auto& current = widget.barPlacement.choice;
    if (std::ranges::find(choices, current) != choices.end() && free(current)) return current;
    for (const auto& key : choices)
        if (free(key)) return key;
    return std::nullopt;
}

std::optional<snowdesktop::BarWidgetDropTarget> DesktopApp::FindBarWidgetDropTarget(
    const std::wstring& id, POINT desktopPoint, const snowdesktop::lua_stack::MemberDrag* memberDrag,
    snowdesktop::BarWidgetDropCapabilities* guides, bool occluded, bool dockEligibilityConfirmed) const
{
    const auto index = FindWidgetIndexById(id);
    if (!widgetEngine_ || index >= widgets_.size()) return {};
    const auto& widget = widgets_[index];
    const bool wholeDock = dockEligibilityConfirmed || CanDockLuaWidget(widget);
    // Resolve the two lanes independently. Never arm the live Ctrl gesture here:
    // leaving a member-only lane must immediately resume dragging the whole stack.
    const bool dockStack = snowdesktop::IsDockWidgetPosition(widget.barPlacement.position);
    const auto active = !memberDrag && widget.type == DesktopWidgetType::LuaStack &&
        widget.childWidgetIds.size() >= 2 && (!widget.barPlacement.OnBar() || dockStack)
        ? snowdesktop::lua_stack::Active(widgets_, index) : widgets_.size();
    const bool hasMember = active < widgets_.size() && !snowdesktop::lua_stack::IsStorageMember(widgets_[active]) &&
        (!dockStack || widgets_[active].id == barWidgetPointer_.contentId);
    const auto& statusWidget = hasMember ? widgets_[active] : widget;
    const auto& dockWidget = wholeDock ? widget : statusWidget;
    const bool allowDock = wholeDock || (hasMember && CanDockLuaWidget(dockWidget));
    const auto data = widgetEngine_->GetBarPresentation(statusWidget.id);
    const auto choiceFor = [this](const DesktopWidget& candidate, bool dock) {
        return AvailableBarChoice(candidate, dock, snowdesktop::lua_stack::Placement(widgets_, candidate).visibility);
    };
    auto statusChoice = data ? choiceFor(statusWidget, false) : std::nullopt;
    auto dockChoice = allowDock ? choiceFor(dockWidget, true) : std::nullopt;
    if (barWidgetPointer_.dragging)
    {
        // A shortcut can only move to a vacant lane supporting shortcuts.
        // For a detached member the source lane belongs to the stack.
        const bool fromDock = memberDrag || dockStack;
        const auto& placement = statusWidget.barPlacement;
        if (fromDock && placement.DockReference() &&
            (placement.OnStatus() || !data || !data->KeepsDesktopByDefault()))
            statusChoice.reset();
        if (!fromDock && (placement.shortcut || placement.dockPrimary) &&
            (!data || !data->OffersModeChoice(true) ||
             snowdesktop::lua_stack::DockOwner(widgets_, id) < widgets_.size()))
            dockChoice.reset();
    }
    const snowdesktop::BarWidgetDropCapabilities allowed{
        statusChoice && data && !data->statusContent && !data->statusGlyph.empty(),
        dockChoice.has_value(), statusChoice && data && data->statusContent,
        dockChoice && dockWidget.type == DesktopWidgetType::LuaStack};
    if (guides) *guides = allowed;
    if (!allowed || occluded) return {};
    const auto* content = ResolveLuaWidgetContent(&dockWidget);
    const auto& renderId = content ? content->id : dockWidget.id;
    const auto resolveStack = [&](snowdesktop::BarWidgetDropTarget target) {
        const bool dock = snowdesktop::IsDockWidgetPosition(target.position);
        target.draggedId = dock ? dockWidget.id : statusWidget.id;
        target.wholeStack = dock && allowed.dockWholeStack;
        target.memberOwnerId = target.draggedId == id ? std::wstring{} : id;
        target.choice = (dock ? dockChoice : statusChoice).value_or("");
        snowdesktop::lua_stack::MemberDrag implicit;
        const auto* member = memberDrag;
        if (!target.stackTarget.empty() && !target.memberOwnerId.empty() && implicit.Begin(widgets_, index))
            member = &implicit;
        if (!target.stackTarget.empty() && CanCombineDockWidgets(target.draggedId, target.stackTarget, member))
            target.marker = target.stackFrame;
        else
        {
            target.stackTarget.clear();
            target.stackFrame = {};
        }
        return target;
    };
    const POINT screen{desktopPoint.x + virtualLeft_, desktopPoint.y + virtualTop_};
    if (statusBar_)
        if (auto target = statusBar_->FindWidgetDropTarget(screen, id, allowed,
            [this, &dockWidget, &renderId, &dockChoice, &statusChoice](snowdesktop::WidgetBarPosition position,
                HMONITOR monitor, UINT dpi, int height) -> LONG {
                const bool dock = snowdesktop::IsDockWidgetPosition(position);
                const auto& choice = dock ? dockChoice : statusChoice;
                if (choice && widgetEngine_->SupportsSystemReadout(renderId, *choice))
                    return snowdesktop::DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), *choice,
                        generalSettings_.statusBar, snowdesktop::bar_readouts::Presentation(*widgetEngine_, renderId, *choice, BarRoleForMonitor(monitor), dock), dpi, height);
                return dock
                    ? MeasureDockWidgetLength(dockWidget, monitor, height, dpi, false)
                    : widgetEngine_->MeasureWidgetStatusBar(renderId, monitor, dpi, height, statusBar_->MergesDock(monitor));
            }))
            return resolveStack(std::move(*target));
    if (!allowed.dock) return {};
    for (const auto& entry : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(entry.get());
        if (!dock || !IsDockContainerInteractionVisible(dock)) continue;
        if (auto target = dock->WidgetDropTarget(desktopPoint,
            [&](HMONITOR monitor, int thickness, unsigned dpi, bool vertical) -> int {
                if (dockChoice && widgetEngine_->SupportsSystemReadout(renderId, *dockChoice))
                    return snowdesktop::DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), *dockChoice,
                        generalSettings_.statusBar, snowdesktop::bar_readouts::Presentation(
                            *widgetEngine_, renderId, *dockChoice, BarRoleForMonitor(monitor), true),
                        dpi, thickness, nullptr, {}, {}, vertical);
                return MeasureDockWidgetLength(dockWidget, monitor, thickness, dpi, vertical);
            }))
        {
            OffsetRect(&target->marker, virtualLeft_, virtualTop_);
            if (!IsRectEmpty(&target->stackFrame)) OffsetRect(&target->stackFrame, virtualLeft_, virtualTop_);
            return resolveStack(snowdesktop::BarWidgetDropTarget{
                target->trailing ? snowdesktop::WidgetBarPosition::DockTrailing :
                    snowdesktop::WidgetBarPosition::DockLeading,
                target->index, target->marker, target->neighbor, target->afterNeighbor, {},
                target->stackTarget, target->stackFrame, nullptr, static_cast<LONG>(target->insertionLength),
                dock->GetMonitor()});
        }
    }
    return {};
}

bool DesktopApp::PreviewDesktopBarWidgetDrop(std::wstring id, POINT point,
    const snowdesktop::lua_stack::MemberDrag* memberDrag, bool dockEligibilityConfirmed)
{
    barWidgetDesktopPreview_ = true;
    const bool wasRevealed = barWidgetRevealHidden_;
    TrackBarWidgetReveal();
    if (widgetAction_ != WidgetAction::Move || FindWidgetIndexById(id) >= widgets_.size()) return true;
    snowdesktop::BarWidgetDropCapabilities guides;
    // A reveal transition refreshes the bars before the drop target is resolved.
    auto target = FindBarWidgetDropTarget(id, point, memberDrag, &guides, IsPointOccludedByOpenPopup(point),
        dockEligibilityConfirmed && (wasRevealed == barWidgetRevealHidden_));
    SetBarWidgetDropTarget(std::move(target), guides);
    if (!barWidgetDrop_) return false;
    widgetDockTarget_ = false;
    widgetDockTargetContainer_ = nullptr;
    ShowBarWidgetDropHint(point);
    return true;
}

void DesktopApp::CompleteStatusBarLeadingWidgetOrder(std::vector<std::string>& order,
    std::wstring_view except) const
{
    using Position = snowdesktop::WidgetBarPosition;
    std::vector<const DesktopWidget*> leading;
    for (const auto& widget : widgets_)
    {
        if (widget.id == except) continue;
        if (widget.barPlacement.position == Position::StatusLeading)
            leading.push_back(&widget);
        else if (widget.barPlacement.position == Position::StatusMixed && widgetEngine_)
        {
            const auto presentation = widgetEngine_->GetBarPresentation(widget.id);
            if (presentation && !presentation->statusContent && !presentation->statusGlyph.empty())
                leading.push_back(&widget);
        }
    }
    std::stable_sort(leading.begin(), leading.end(), [](const auto* left, const auto* right) {
        return left->barPlacement.order < right->barPlacement.order;
    });
    // Keep recently ordered keys in place. Recover old widget-only ranks by
    // inserting a missing key before its next surviving widget neighbor.
    auto next = order.end();
    for (auto widget = leading.rbegin(); widget != leading.rend(); ++widget)
    {
        auto key = std::string(snowdesktop::kStatusBarLeadingWidgetPrefix) + WideToUtf8((*widget)->id);
        const auto found = std::find(order.begin(), order.end(), key);
        next = found != order.end() ? found : order.insert(next, std::move(key));
    }
}

void DesktopApp::UpdateBarWidgetStatusOrder(std::wstring_view id, const snowdesktop::BarWidgetDropTarget* target,
    std::span<const std::wstring> removedEntries)
{
    if (!settingsController_) return;
    using Position = snowdesktop::WidgetBarPosition;
    auto settings = settingsController_->Snapshot()->values.general;
    auto& status = settings.statusBar;
    const auto updateOrder = [&](std::vector<std::string>& order, Position position,
                                 std::string_view prefix, std::string_view neighbor) {
        const auto previous = order;
        const auto key = std::string(prefix) + WideToUtf8(std::wstring(id));
        const bool inserting = target && target->position == position;
        const bool self = inserting && neighbor == key;
        if (!id.empty() && !self) std::erase(order, key);
        for (const auto& removed : removedEntries)
            std::erase(order, std::string(prefix) + WideToUtf8(removed));
        if (inserting && !self)
        {
            if (position == Position::StatusLeading) CompleteStatusBarLeadingWidgetOrder(order, id);
            auto at = std::find(order.begin(), order.end(), neighbor);
            if (at != order.end() && target->afterNeighbor) ++at;
            order.insert(at, key);
        }
        return order != previous;
    };
    const bool leftChanged = updateOrder(status.leftOrder, Position::StatusLeading,
        snowdesktop::kStatusBarLeadingWidgetPrefix, target ? std::string_view(target->leftNeighbor) : std::string_view{});
    const bool mixedChanged = updateOrder(status.metricOrder, Position::StatusMixed,
        snowdesktop::kStatusBarMetricWidgetPrefix, target ? std::string_view(target->mixedNeighbor) : std::string_view{});
    bool appNameChanged = false;
    if (target && target->afterAppName && !id.empty())
    {
        const auto prefix = target->position == Position::StatusLeading ?
            snowdesktop::kStatusBarLeadingWidgetPrefix : snowdesktop::kStatusBarMetricWidgetPrefix;
        auto placement = snowdesktop::StatusBarAppNameBeside(
            std::string(prefix) + WideToUtf8(std::wstring(id)), *target->afterAppName);
        appNameChanged = status.foregroundAppNameBefore != placement.before || status.foregroundAppNameAfter != placement.after;
        status.foregroundAppNameBefore = std::move(placement.before);
        status.foregroundAppNameAfter = std::move(placement.after);
    }
    const bool readoutsChanged = !applyingReadoutChanges_ && !status.pendingReadoutMigration &&
        snowdesktop::system_readouts::ReflectPlacements(status, widgets_);
    if (!leftChanged && !mixedChanged && !appNameChanged && !readoutsChanged) return;
    settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
    uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
        if (settingsController_) (void)settingsController_->FlushPending();
    });
}

namespace
{
// Resolve every member before committing the proposed stack. The existing
// bar can already occupy a choice, and two incoming members may request it.
template<class Available>
bool AssignDockChoices(std::vector<DesktopWidget>& proposed, const DesktopWidget& source,
    int visibility, const WidgetEngine& engine, Available available)
{
    std::vector<const DesktopWidget*> assigned;
    for (const auto& id : snowdesktop::lua_stack::Members(source))
    {
        auto member = std::ranges::find(proposed, id, &DesktopWidget::id);
        if (member == proposed.end()) return false;
        const auto choices = engine.BarChoices(id);
        if (choices.empty()) continue;
        const auto canUse = [&](const std::string& key) {
            return std::ranges::none_of(assigned, [&](const auto* other) {
                return other->packageId == member->packageId && other->barPlacement.choice == key;
            }) && available(*member, visibility, key).has_value();
        };
        auto& choice = member->barPlacement.choice;
        if (std::ranges::find(choices, choice) == choices.end() || !canUse(choice))
        {
            const auto first = std::ranges::find_if(choices, canUse);
            if (first == choices.end()) return false;
            choice = *first;
        }
        assigned.push_back(&*member);
    }
    return true;
}
}

bool DesktopApp::CommitBarWidgetDrop(
    const std::wstring& id, const snowdesktop::BarWidgetDropTarget& target,
    const snowdesktop::lua_stack::MemberDrag* memberDrag, std::optional<bool> shortcutChoice, bool fromBar)
{
    auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgetEngine_) return false;
    const auto data = widgetEngine_->GetBarPresentation(id);
    const bool dock = snowdesktop::IsDockWidgetPosition(target.position);
    const bool mixed = target.position == snowdesktop::WidgetBarPosition::StatusMixed;
    if ((dock ? !CanDockLuaWidget(widgets_[index]) :
        !data || (mixed ? !data->statusContent : data->statusContent || data->statusGlyph.empty())) ||
        BarWidgetMonitors(dock).empty()) return false;
    const int sourceVisibility = snowdesktop::lua_stack::Placement(widgets_, widgets_[index]).visibility;
    const auto choice = AvailableBarChoice(widgets_[index], dock, sourceVisibility, target.choice);
    if (!choice) return false;
    if (memberDrag && memberDrag->MemberIndex(widgets_) != index) return false;
    using namespace snowdesktop;
    const auto previous = widgets_[index].barPlacement;
    const auto dockOwner = lua_stack::DockOwner(widgets_, id);
    const bool wasDock = IsDockWidgetPosition(previous.position) || dockOwner < widgets_.size();
    const bool dual = previous.OnStatus() && wasDock;
    const bool crossing = dock ? previous.OnStatus() : wasDock;
    const bool keepOther = crossing && (fromBar ? shortcutChoice.value_or(dual) : previous.shortcut);
    const bool keepDesktop = fromBar ? previous.shortcut : shortcutChoice.value_or(previous.shortcut);

    // A second lane references the same instance. Keep the status id stable
    // for its metric order and use the Dock frame id for hit testing.
    if (dock && keepOther && previous.OnStatus())
    {
        if (dual && widgets_[dockOwner].childWidgetIds.size() != 1) return false;
        auto proposed = widgets_;
        auto& card = proposed[index];
        const auto frameId = dual ? widgets_[dockOwner].id : MakeNewWidgetId();
        card.barPlacement.shortcut = keepDesktop;
        card.barPlacement.dockPrimary = !keepDesktop && (!fromBar || previous.dockPrimary);
        card.barPlacement.nativeShortcut = keepDesktop && previous.Native();
        if (!keepDesktop)
        {
            card.gridCell = {};
            card.bounds = {};
            card.selected = false;
        }
        if (!dual)
        {
            DesktopWidget frame;
            frame.id = frameId;
            frame.type = DesktopWidgetType::LuaStack;
            frame.childWidgetIds = {id};
            frame.activeCategoryId = id;
            frame.gridSpan = card.gridSpan;
            frame.barPlacement.position = target.position;
            frame.barPlacement.order = (std::numeric_limits<int>::max)();
            frame.barPlacement.visibility = previous.visibility;
            proposed.push_back(std::move(frame));
        }
        if (!keepDesktop && memberDrag && !fromBar)
        {
            const auto owner = memberDrag->OwnerIndex(widgets_);
            if (owner >= proposed.size()) return false;
            std::erase(proposed[owner].childWidgetIds, id);
            lua_stack::Normalize(proposed);
            lua_stack::Dissolve(proposed);
        }
        widgets_.swap(proposed);
        if (CommitBarWidgetDrop(frameId, target, nullptr)) return true;
        widgets_.swap(proposed);
        return false;
    }

    if (!target.stackTarget.empty())
        return dock && CommitDockWidgetStack(id, target.stackTarget, memberDrag,
            fromBar && !keepOther ? std::optional{previous.shortcut} : shortcutChoice);
    const bool keepDock = !dock && keepOther;
    const bool shortcut = data && (data->OffersModeChoice(dock)
        ? (fromBar || keepDock ? keepDesktop : shortcutChoice.value_or(previous.OnBar() ? previous.shortcut : !dock))
        : !dock && data->KeepsDesktopByDefault());
    const bool detachDockMember = !keepDock && dockOwner < widgets_.size();
    const auto ownerIndex = snowdesktop::lua_stack::Owner(widgets_, id);
    std::optional<GridCell> desktopCell;
    bool nativeShortcut = shortcut && widgets_[index].barPlacement.Native();
    if (shortcut && !nativeShortcut && widgets_[index].gridCell.pageId.empty() &&
        (ownerIndex >= widgets_.size() || ownerIndex == dockOwner))
    {
        std::optional<POINT> desktopPoint;
        if (!IsRectEmpty(&target.marker))
            desktopPoint = POINT{(target.marker.left + target.marker.right) / 2 - virtualLeft_,
                (target.marker.top + target.marker.bottom) / 2 - virtualTop_};
        if (!generalSettings_.softwareDesktopEnabled && !customDesktopVisible_ && nativeWidgets_)
        {
            auto& card = widgets_[index];
            POINT point = desktopPoint.value_or(POINT{});
            point.x += virtualLeft_;
            point.y += virtualTop_;
            if (!nativeWidgets_->Add(card, point)) return false;
            nativeShortcut = true;
        }
        else
        {
            desktopCell = FindBarWidgetReturnCell(widgets_[index], desktopPoint);
            if (!desktopCell) return false;
        }
    }

    // A mapped member can become a bar-only component. Retain the old stack
    // objects until LayoutItems has rebuilt the desktop wrappers.
    std::vector<DesktopWidget> retiredWidgets;
    std::vector<std::wstring> removedEntries;
    if (keepDock && dockOwner >= widgets_.size())
    {
        DesktopWidget frame;
        frame.id = MakeNewWidgetId();
        frame.type = DesktopWidgetType::LuaStack;
        frame.childWidgetIds = {id};
        frame.activeCategoryId = id;
        frame.gridSpan = widgets_[index].gridSpan;
        frame.barPlacement = previous;
        frame.barPlacement.shortcut = false;
        frame.barPlacement.nativeShortcut = false;
        frame.barPlacement.choice.clear();
        retiredWidgets = widgets_;
        retiredWidgets.push_back(std::move(frame));
        widgets_.swap(retiredWidgets);
    }
    else if (dock && widgets_[index].type == DesktopWidgetType::LuaStack)
    {
        CollectStatusOrderEntries(widgets_[index], removedEntries);
        auto placement = widgets_[index].barPlacement;
        placement.position = target.position;
        retiredWidgets = widgets_;
        if (!AssignDockChoices(retiredWidgets, widgets_[index], placement.visibility, *widgetEngine_,
            [this](const auto& member, int mask, const auto& key) {
                return AvailableBarChoice(member, true, mask, key);
            })) return false;
        if (!snowdesktop::lua_stack::PlaceOnDock(retiredWidgets, index, placement)) return false;
        // The common insertion logic below still needs the source lane.
        retiredWidgets[index].barPlacement = widgets_[index].barPlacement;
        widgets_.swap(retiredWidgets);
    }
    else if (detachDockMember || (!shortcut && ownerIndex < widgets_.size()))
    {
        retiredWidgets = widgets_;
        if (detachDockMember) std::erase(retiredWidgets[dockOwner].childWidgetIds, id);
        if (!shortcut && ownerIndex < widgets_.size() && ownerIndex != dockOwner)
        {
            retiredWidgets[index].gridSpan = retiredWidgets[ownerIndex].gridSpan;
            std::erase(retiredWidgets[ownerIndex].childWidgetIds, id);
        }
        snowdesktop::lua_stack::Normalize(retiredWidgets);
        snowdesktop::lua_stack::Dissolve(retiredWidgets);
        const auto member = std::ranges::find(retiredWidgets, id, &DesktopWidget::id);
        if (member == retiredWidgets.end()) return false;
        index = static_cast<size_t>(member - retiredWidgets.begin());
        widgets_.swap(retiredWidgets);
        keyboardNavInsideWidget_ = false;
        keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    }

    auto& widget = widgets_[index];
    const bool wasOnStatusBar = widget.barPlacement.OnBar() &&
        !snowdesktop::IsDockWidgetPosition(widget.barPlacement.position);
    std::vector<DesktopWidget*> order;
    for (auto& entry : widgets_)
        if (entry.barPlacement.position == target.position &&
            (!dock || !entry.barPlacement.shortcut || snowdesktop::lua_stack::DockOwner(widgets_, entry.id) >= widgets_.size()))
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
    widget.barPlacement.visibility = sourceVisibility;
    widget.barPlacement.position = target.position;
    widget.barPlacement.choice = *choice;
    widget.barPlacement.shortcut = shortcut;
    widget.barPlacement.nativeShortcut = nativeShortcut;
    widget.barPlacement.dockPrimary = keepDock && !shortcut &&
        (dual ? previous.dockPrimary : fromBar);
    if (desktopCell) widget.gridCell = *desktopCell;
    if (!shortcut)
    {
        widget.gridCell = {};
        widget.bounds = {};
        widget.selected = false;
    }
    for (size_t position = 0; position < order.size(); ++position)
        order[position]->barPlacement.order = static_cast<int>(position);
    if (!dock || wasOnStatusBar || !removedEntries.empty())
        UpdateBarWidgetStatusOrder(id, &target, removedEntries);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    RefreshBarWidgetPresentation();
    return true;
}

bool DesktopApp::CommitDockWidgetStack(const std::wstring& sourceId, const std::wstring& targetId,
    const snowdesktop::lua_stack::MemberDrag* memberDrag, std::optional<bool> shortcutChoice)
{
    if (!CanCombineDockWidgets(sourceId, targetId, memberDrag)) return false;
    const auto moving = FindWidgetIndexById(sourceId);
    const auto source = memberDrag ? memberDrag->OwnerIndex(widgets_) : moving;
    const auto target = FindWidgetIndexById(targetId);
    std::vector<std::wstring> removedEntries;
    CollectStatusOrderEntries(widgets_[moving], removedEntries);
    CollectStatusOrderEntries(widgets_[target], removedEntries);
    auto proposed = widgets_;
    if (!AssignDockChoices(proposed, widgets_[moving], widgets_[target].barPlacement.visibility, *widgetEngine_,
        [this](const auto& member, int mask, const auto& key) {
            return AvailableBarChoice(member, true, mask, key);
        })) return false;
    auto& placement = proposed[moving].barPlacement;
    if (shortcutChoice && proposed[moving].type == DesktopWidgetType::LuaScript)
    {
        const bool native = placement.Native();
        placement.position = *shortcutChoice ? widgets_[target].barPlacement.position :
            snowdesktop::WidgetBarPosition::Desktop;
        placement.shortcut = *shortcutChoice;
        placement.nativeShortcut = *shortcutChoice && native;
    }
    if (!snowdesktop::lua_stack::Combine(proposed, source, target, MakeNewWidgetId(), memberDrag, nullptr, true))
        return false;

    // Keep the existing model alive until its presentation is replaced.
    widgets_.swap(proposed);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    if (!removedEntries.empty()) UpdateBarWidgetStatusOrder({}, nullptr, removedEntries);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    RefreshBarWidgetPresentation();
    return true;
}

bool DesktopApp::SplitDockWidgetStack(const std::wstring& stackId, const std::wstring& memberId)
{
    const auto owner = FindWidgetIndexById(stackId);
    const auto member = FindWidgetIndexById(memberId);
    if (owner >= widgets_.size() || member >= widgets_.size() ||
        !snowdesktop::IsDockWidgetPosition(widgets_[owner].barPlacement.position) ||
        !CanDockLuaWidget(widgets_[member])) return false;

    snowdesktop::lua_stack::MemberDrag detach;
    if (!detach.Begin(widgets_, owner) || detach.MemberIndex(widgets_) != member) return false;
    auto placement = widgets_[owner].barPlacement;
    auto proposed = widgets_;
    std::vector<DesktopWidget*> order;
    for (auto& entry : proposed)
        if (entry.barPlacement.position == placement.position &&
            (!entry.barPlacement.shortcut || snowdesktop::lua_stack::DockOwner(proposed, entry.id) >= proposed.size()))
            order.push_back(&entry);
    std::stable_sort(order.begin(), order.end(), [](const auto* left, const auto* right) {
        return left->barPlacement.order < right->barPlacement.order;
    });
    int next = 0;
    for (auto* entry : order)
    {
        entry->barPlacement.order = next++;
        if (entry->id == stackId) placement.order = next++;
    }
    if (!detach.DetachToDock(proposed, placement)) return false;
    widgets_.swap(proposed);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    RefreshBarWidgetPresentation();
    return true;
}

namespace
{
// An all-mapped stack has no new footprint. Use its front card for the removal hint.
const DesktopWidget* DockReturnAnchor(const std::vector<DesktopWidget>& widgets, size_t index, bool member)
{
    if (index >= widgets.size()) return nullptr;
    const auto& widget = widgets[index];
    if (member ? widget.barPlacement.DockReference() :
        (widget.barPlacement.shortcut || widget.barPlacement.dockPrimary)) return &widget;
    if (widget.type != DesktopWidgetType::LuaStack || !snowdesktop::IsDockWidgetPosition(widget.barPlacement.position) ||
        !snowdesktop::lua_stack::ReturningMembers(widgets, widget).empty()) return nullptr;
    const auto active = snowdesktop::lua_stack::Active(widgets, index);
    return active < widgets.size() ? &widgets[active] : nullptr;
}
}

std::optional<GridCell> DesktopApp::FindBarWidgetDesktopDropCell(const std::wstring& id, POINT point, bool detaching) const
{
    const POINT screen{point.x + virtualLeft_, point.y + virtualTop_};
    const auto* page = GridPageFromPoint(point);
    if (!customDesktopVisible_ || !page || !PtInRect(&page->workArea, point) ||
        GetDockContainerAtPoint(point) || IsExternalDropWindowAt(point) || IsPointOccludedByOpenPopup(point) ||
        (statusBar_ && statusBar_->ContainsPoint(screen))) return {};
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size()) return {};
    const auto& widget = widgets_[index];
    if (const auto* anchor = DockReturnAnchor(widgets_, index, detaching))
    {
        const auto& home = ResolveLuaWidgetFrameOwner(*anchor).gridCell;
        return home.pageId.empty() ? std::optional{GridCell{}} : std::optional{home};
    }
    const auto span = ResolveBarWidgetDesktopSpan(widget, page);
    if (!span) return {};
    const GridCell cell = (detaching || widget.barPlacement.ReplacesDesktop())
        ? ResolveGridSpanDragCell(gridPages_, point, {0.5, 0.5}, *span, page)
        : ResolveLuaWidgetFrameOwner(widget).gridCell;
    if ((detaching || widget.barPlacement.ReplacesDesktop()) &&
        !snowdesktop::grid_occupancy::Fits(*page, cell, *span)) return {};
    return cell.pageId.empty() ? std::nullopt : std::optional{cell};
}

bool DesktopApp::CanMoveBarWidgetToDesktopPage() const
{
    if (!barWidgetPointer_.dragging) return false;
    const auto index = FindWidgetIndexById(barWidgetPointer_.DesktopDraggedId());
    return index < widgets_.size() && !DockReturnAnchor(widgets_, index, barWidgetPointer_.DesktopMember() != nullptr) &&
        (barWidgetPointer_.DesktopMember() || widgets_[index].barPlacement.ReplacesDesktop());
}

std::wstring DesktopApp::FindBarWidgetDesktopStackTarget(const std::wstring& id, POINT point,
    const snowdesktop::lua_stack::MemberDrag* memberDrag) const
{
    const auto source = memberDrag ? memberDrag->OwnerIndex(widgets_) : FindWidgetIndexById(id);
    if (source >= widgets_.size() || !widgets_[source].barPlacement.ReplacesDesktop()) return {};
    const auto target = HitTestWidgetPairTarget(point, source, {}, memberDrag);
    return target < widgets_.size() && CanStackLuaWidgets(source, target, memberDrag) ? widgets_[target].id : std::wstring{};
}

void DesktopApp::SetBarWidgetDesktopDropPreview(std::optional<GridCell> cell, std::wstring stackTarget,
    bool presentImmediately)
{
    if (!stackTarget.empty()) cell.reset();
    const bool sameCell = cell.has_value() == barWidgetDesktopDropCell_.has_value() &&
        (!cell || (cell->pageId == barWidgetDesktopDropCell_->pageId &&
            cell->column == barWidgetDesktopDropCell_->column && cell->row == barWidgetDesktopDropCell_->row));
    if (sameCell && barWidgetDesktopStackTarget_ == stackTarget) return;
    barWidgetDesktopDropCell_ = std::move(cell);
    barWidgetDesktopStackTarget_ = std::move(stackTarget);
    if (!hwnd_) return;
    RECT client{};
    if (!GetClientRect(hwnd_, &client)) return;
    RECT damage = desktopForegroundTooltipDamage_.IncludePrevious({}, client);
    if (!barWidgetDesktopStackTarget_.empty())
    {
        const auto target = FindWidgetIndexById(barWidgetDesktopStackTarget_);
        if (target < widgets_.size())
        {
            const auto& widget = widgets_[target];
            auto bounds = GetWidgetPlacementTargetRect(widget);
            if (IsRectEmpty(&bounds)) bounds = widget.bounds;
            if (!IsRectEmpty(&bounds))
            {
                const int padding = ScaleWidgetCu(8.0f, widget.cellScale);
                InflateRect(&bounds, padding, padding);
                UnionRect(&damage, &damage, &bounds);
            }
        }
    }
    else if (barWidgetDesktopDropCell_)
    {
        const auto& target = *barWidgetDesktopDropCell_;
        const auto index = FindWidgetIndexById(barWidgetPointer_.DesktopDraggedId());
        if (index < widgets_.size())
        {
            const auto& widget = widgets_[index];
            const auto& frameOwner = widget.barPlacement.shortcut ? ResolveLuaWidgetFrameOwner(widget) : widget;
            if (const auto span = ResolveBarWidgetDesktopSpan(frameOwner, FindGridPage(gridPages_, target.pageId)))
            {
                DesktopWidget frame;
                frame.gridCell = target;
                frame.bounds = GetGridRect(gridPages_, target, *span);
                if (!IsRectEmpty(&frame.bounds))
                {
                    RECT bounds = UnionCopy(frame.bounds, GetExpandedWidgetFrameRect(frame));
                    InflateRect(&bounds, 4, 4);
                    UnionRect(&damage, &damage, &bounds);
                }
            }
        }
    }
    if (IsRectEmpty(&damage)) return;
    snowdesktop::performance::Scope previewScope("desktop", "bar_widget_drop.preview");
    if (!presentImmediately || !PresentDesktopForegroundComposition(damage))
        InvalidateRect(hwnd_, &damage, FALSE);
}

std::optional<GridCell> DesktopApp::FindBarWidgetReturnCell(
    const DesktopWidget& widget, std::optional<POINT> desktopPoint, std::optional<GridSpan> span)
{
    std::unordered_set<std::wstring> occupied;
    for (const auto& other : widgets_)
        if (other.id != widget.id && !other.gridCell.pageId.empty() &&
            !other.barPlacement.ReplacesDesktop() && !IsGroupedWidget(other))
            snowdesktop::grid_occupancy::MarkWidget(occupied, other);
    for (const auto& item : items_)
        if (!item.name.empty() && !item.gridCell.pageId.empty() && item.gridCell.pageId != kDockPageId &&
            !IsItemInAnyWidget(item))
            MarkGridArea(occupied, item.gridCell, item.gridSpan);

    const auto* preferred = desktopPoint ? GridPageFromPoint(*desktopPoint) : GetFirstPageGridPage();
    GridCell cell;
    if (!FindDockReturnCell(occupied, preferred ? preferred->id : L"", 0, span.value_or(widget.gridSpan), cell))
        return {};
    return cell;
}

bool DesktopApp::RemoveBarWidgetPlacement(const std::wstring& id, std::optional<GridCell> desktopCell,
    std::optional<POINT> desktopPoint, bool fromDockMember)
{
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgets_[index].barPlacement.OnBar()) return false;
    // Remove only Dock references. Keep the previous containers alive until
    // the remaining bar-only members have a valid placement and layout.
    const auto& source = widgets_[index];
    const bool stack = source.type == DesktopWidgetType::LuaStack;
    const auto dockOwner = snowdesktop::lua_stack::DockOwner(widgets_, id);
    if (!fromDockMember && source.barPlacement.OnStatus() && dockOwner < widgets_.size())
    {
        // Removing the status mapping promotes the existing Dock frame.
        // Moving the status original to the desktop leaves a Dock shortcut.
        if (source.barPlacement.shortcut || source.barPlacement.dockPrimary)
        {
            auto proposed = widgets_;
            auto& card = proposed[index];
            const bool native = card.barPlacement.Native();
            const bool shortcut = card.barPlacement.shortcut;
            const auto choice = card.barPlacement.choice;
            card.barPlacement = proposed[dockOwner].barPlacement;
            card.barPlacement.shortcut = shortcut;
            card.barPlacement.nativeShortcut = native;
            card.barPlacement.choice = choice;
            if (!shortcut) card.barPlacement.position = snowdesktop::WidgetBarPosition::Desktop;
            snowdesktop::lua_stack::Normalize(proposed);
            snowdesktop::lua_stack::Dissolve(proposed);
            widgets_.swap(proposed);
            UpdateBarWidgetStatusOrder(id, nullptr);
            ApplyPageMapping();
            LayoutItems();
            RequestLayoutSave();
            RefreshBarWidgetPresentation();
            return true;
        }
    }
    if (stack && source.childWidgetIds.size() == 1)
    {
        const auto active = snowdesktop::lua_stack::Active(widgets_, index);
        if (active < widgets_.size() && widgets_[active].barPlacement.dockPrimary)
        {
            const auto childId = widgets_[active].id;
            return RemoveBarWidgetPlacement(childId, desktopCell, desktopPoint, true);
        }
    }
    if (fromDockMember && source.barPlacement.dockPrimary && dockOwner < widgets_.size())
    {
        const auto home = desktopCell ? desktopCell : FindBarWidgetReturnCell(source, desktopPoint);
        if (!home) return false;
        auto proposed = widgets_;
        std::erase(proposed[dockOwner].childWidgetIds, id);
        snowdesktop::lua_stack::Unmap(proposed[index]);
        proposed[index].gridCell = *home;
        snowdesktop::lua_stack::Normalize(proposed);
        snowdesktop::lua_stack::Dissolve(proposed);
        widgets_.swap(proposed);
        const auto moving = FindWidgetIndexById(id);
        if (moving >= widgets_.size() || !PlaceWidgetWithDisplacement(moving, *home, widgets_[moving].gridSpan, false))
        {
            widgets_.swap(proposed);
            return false;
        }
        RefreshBarWidgetPresentation();
        return true;
    }
    if (stack || ((fromDockMember || !source.barPlacement.OnStatus()) && dockOwner < widgets_.size()))
    {
        const auto returning = snowdesktop::lua_stack::ReturningMembers(widgets_, source);
        if (!stack || returning.size() != source.childWidgetIds.size())
        {
            auto proposed = widgets_;
            auto& shell = proposed[stack ? index : dockOwner];
            std::erase_if(shell.childWidgetIds, [&](const auto& childId) {
                if (!stack && childId != id) return false;
                auto child = std::ranges::find(proposed, childId, &DesktopWidget::id);
                if (child == proposed.end() || !child->barPlacement.DockReference()) return false;
                snowdesktop::lua_stack::Unmap(*child);
                return true;
            });
            const std::wstring remainingId = stack && !returning.empty()
                ? (returning.size() == 1 ? returning.front() : shell.id) : L"";
            snowdesktop::lua_stack::Normalize(proposed);
            snowdesktop::lua_stack::Dissolve(proposed);
            widgets_.swap(proposed);
            if (!remainingId.empty())
            {
                const auto remaining = FindWidgetIndexById(remainingId);
                const bool singleDual = remaining < widgets_.size() && widgets_[remaining].barPlacement.dockPrimary;
                const auto& next = singleDual ? widgets_[remaining].id : remainingId;
                if (RemoveBarWidgetPlacement(next, desktopCell, desktopPoint, singleDual)) return true;
                widgets_.swap(proposed);
                return false;
            }
            ApplyPageMapping();
            LayoutItems();
            RequestLayoutSave();
            RefreshBarWidgetPresentation();
            return true;
        }
    }
    auto& widget = widgets_[index];
    // Removing a shortcut leaves the desktop card exactly where it was.
    const bool keepNativeCard = widget.barPlacement.Native() && widget.barPlacement.shortcut;
    const bool restoreDesktop = !keepNativeCard && widget.barPlacement.ReplacesDesktop();
    if (restoreDesktop && !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled &&
        nativeWidgets_ && snowdesktop::lua_stack::IsSurface(widget.type))
    {
        POINT screen{};
        if (desktopPoint) screen = {desktopPoint->x + virtualLeft_, desktopPoint->y + virtualTop_};
        else GetCursorPos(&screen);
        return MoveWidgetToNativeDesktop(id, screen, nullptr, !desktopPoint);
    }
    std::optional<GridCell> returnCell;
    const auto previousSpan = widget.gridSpan;
    if (restoreDesktop)
    {
        const auto* page = desktopCell ? FindGridPage(gridPages_, desktopCell->pageId) :
            desktopPoint ? GridPageFromPoint(*desktopPoint) : GetFirstPageGridPage();
        auto span = ResolveBarWidgetDesktopSpan(widget, page);
        if (!span && !desktopCell) span = ResolveBarWidgetDesktopSpan(widget);
        if (!span) return false;
        if (desktopCell)
        {
            if (!page || !snowdesktop::grid_occupancy::Fits(*page, *desktopCell, *span)) return false;
        }
        else
        {
            returnCell = FindBarWidgetReturnCell(widget, desktopPoint, span);
            if (!returnCell) return false;
        }
        widget.gridSpan = *span;
    }
    const auto previous = widget.barPlacement;
    if (stack)
        for (const auto& childId : widget.childWidgetIds)
        {
            auto& member = widgets_[FindWidgetIndexById(childId)];
            if (member.barPlacement.dockPrimary) snowdesktop::lua_stack::Unmap(member);
        }
    widget.barPlacement = {};
    if (dockOwner < widgets_.size() && previous.OnStatus())
    {
        widget.barPlacement = widgets_[dockOwner].barPlacement;
        widget.barPlacement.shortcut = true;
        widget.barPlacement.choice = previous.choice;
    }
    if (keepNativeCard) widget.barPlacement.position = snowdesktop::WidgetBarPosition::NativeDesktop;
    if (restoreDesktop && desktopCell)
    {
        if (!PlaceWidgetWithDisplacement(index, *desktopCell, widget.gridSpan, false))
        {
            widgets_[index].barPlacement = previous;
            widgets_[index].gridSpan = previousSpan;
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
    if (widgetEngine_ && dockOwner >= widgets_.size()) widgetEngine_->SetWidgetBarVisible(id, false);
    if (!snowdesktop::IsDockWidgetPosition(previous.position))
        UpdateBarWidgetStatusOrder(id, nullptr);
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
    const bool stack = dock && type == DesktopWidgetType::LuaStack && widgets_[index].childWidgetIds.size() >= 2;
    const auto* active = ResolveLuaWidgetContent(&widgets_[index]);
    if (!active) return;
    const std::wstring contentId = active->id;
    const bool mapped = dock ? active->barPlacement.DockReference() :
        active->barPlacement.shortcut || active->barPlacement.dockPrimary;
    const auto modTarget = widgetEngine_ ? widgetEngine_->ModSettingsTarget(contentId) : std::wstring{};
    const auto monitor = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
    const auto currentIndex = [&] {
        const auto current = FindWidgetIndexById(id);
        return current < widgets_.size() && widgets_[current].type == type &&
            widgets_[current].packageId == packageId && widgets_[current].barPlacement.position == placement.position
            ? current : widgets_.size();
    };
    const auto sameContent = [&] {
        const auto current = currentIndex();
        const auto* content = current < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[current]) : nullptr;
        return content && content->id == contentId;
    };
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    PrepareMenuIconsForPoint(screen);
    constexpr UINT firstRole = 43000, moveOut = 43003, splitCurrent = 43004;
    snowdesktop::LuaStackSwitchMenu stackSwitch;

    if (settingsWindow_)
    {
        if (modTarget.empty() || widgetEngine_->HasPositionSettings(contentId, dock))
            AppendWidgetContextMenuQuickAction(menu, kContextWidgetEdit,
                _LW(modTarget.empty() ? "app.interact.detailed_settings" : "app.widget.mod_local"), L"\uF6A9");
        if (!modTarget.empty())
        {
            AppendWidgetContextMenuQuickAction(menu, kContextWidgetInstanceSettings,
                _LW("app.widget.mod_global"), snowdesktop::menu_fluent_glyphs::kWidgetGlobalSettings);
        }
    }
    if (!mapped) AppendWidgetContextMenuQuickAction(menu, kContextWidgetDelete,
        _LW("app.lua_stack.remove_current"), L"\uF34C");
    constexpr UINT firstChoice = 43100, firstToggle = 43200, firstMode = 43300, follow = 43305, hideCurrent = 43306;
    const auto role = BarRoleForMonitor(monitor);
    const auto* metric = UseStatusReadout(*widgetEngine_, *active)
        ? snowdesktop::StatusBarMetricForKey(active->barPlacement.choice) : nullptr;
    const auto* field = metric ? metric->readout : nullptr;
    const auto appendGroup = [&](HMENU group, const wchar_t* title, const wchar_t* icon) {
        const auto handle = reinterpret_cast<UINT_PTR>(group);
        if (AppendMenuW(menu, MF_POPUP, handle, title))
            SetMenuItemIcon(menu, handle, icon, MenuIconFont::FluentRegular);
        else DestroyMenu(group);
    };
    if (field)
    {
        bool inherited = false;
        const auto mode = snowdesktop::bar_readouts::Mode(*widgetEngine_, contentId, *field, role, dock, &inherited);
        HMENU modes = CreatePopupMenu();
        for (int indexMode = 0; indexMode < field->ChoiceCount(); ++indexMode)
            AppendMenuW(modes, MF_STRING | (!inherited && static_cast<int>(mode) == indexMode ? MF_CHECKED : 0),
                firstMode + indexMode, _LW(field->ChoiceLabel(indexMode)));
        if (role != BarMonitorRole::First)
        {
            AppendMenuW(modes, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(modes, MF_STRING | (inherited ? MF_CHECKED : 0), follow,
                _LW("settings.bar.monitorOverrides.follow"));
        }
        appendGroup(modes, _LW(field->label), L"\uED69"); // text_wrap_20_regular
    }
    std::vector<std::string> choices;
    const auto matching = [&](const std::string& key) {
        const auto current = currentIndex();
        if (current < widgets_.size() && (placement.choice.empty() ? choices.front() : placement.choice) == key)
            return widgets_.begin() + static_cast<std::ptrdiff_t>(current);
        for (const auto* entry : GetBarWidgets(monitor, dock))
        {
            const auto& choice = entry->barPlacement.choice;
            if (entry->packageId == packageId && (choice.empty() ? choices.front() : choice) == key)
                return std::ranges::find(widgets_, entry->id, &DesktopWidget::id);
        }
        return widgets_.end();
    };
    if (!stack && widgetEngine_)
    {
        const auto declared = widgetEngine_->BarChoices(contentId);
        choices.assign(declared.begin(), declared.end());
        if (!choices.empty())
        {
            HMENU options = CreatePopupMenu(), manage = CreatePopupMenu();
            for (size_t n = 0; n < choices.size(); ++n)
            {
                const auto& key = choices[n];
                const auto* info = snowdesktop::StatusBarMetricForKey(key);
                const auto glyph = info && widgetEngine_->SupportsSystemReadout(contentId, key)
                    ? info->glyph : snowdesktop::menu_fluent_glyphs::kContentLayout;
                const auto label = widgetEngine_->BarChoiceTitle(contentId, key);
                const auto enabled = matching(key) != widgets_.end();
                const auto state = label + L"\t" + _LW(enabled ? "app.interact.on" : "app.interact.off");
                const auto selected = widgetEngine_->CurrentBarChoice(contentId) == key;
                if (selected)
                {
                    AppendMenuW(menu, MF_STRING, hideCurrent, state.c_str());
                    SetMenuItemIcon(menu, hideCurrent, glyph, MenuIconFont::FluentRegular);
                }
                const auto current = selected ? label + L"\t" + _LW("statusBar.menu.current") : label;
                AppendMenuW(manage, MF_STRING, firstToggle + n, state.c_str());
                SetMenuItemIcon(manage, firstToggle + n, glyph, MenuIconFont::FluentRegular);
                AppendMenuW(options, MF_STRING | (selected || AvailableBarChoice(*active, dock, placement.visibility, key) ? 0 : MF_GRAYED),
                    firstChoice + n, current.c_str());
                SetMenuItemIcon(options, firstChoice + n, glyph, MenuIconFont::FluentRegular);
            }
            appendGroup(manage, ManageBarMenuLabel(), snowdesktop::menu_fluent_glyphs::kContentLayout);
            appendGroup(options, BarChoiceMenuLabel(), snowdesktop::menu_fluent_glyphs::kCategoryBar);
        }
    }
    if (stack)
    {
        const auto [detach, move] = DockStackMoveLabels();
        AppendWidgetContextMenuQuickAction(menu, splitCurrent, mapped ? _LW("app.dock.remove_mapping") : detach, L"\uF582");
        AppendWidgetContextMenuQuickAction(menu, moveOut, move, L"\uF582");
        if (!ResolveBarWidgetDesktopSpan(widgets_[index])) EnableMenuItem(menu, moveOut, MF_BYCOMMAND | MF_GRAYED);
        stackSwitch.Append(menu, widgets_, index, active);
        SetMenuItemIcon(menu, snowdesktop::LuaStackSwitchMenu::kSubmenuCommand,
            snowdesktop::menu_fluent_glyphs::kPages, MenuIconFont::FluentRegular);
    }
    else if (mapped || (modTarget.empty() && choices.empty()))
        AppendWidgetContextMenuQuickAction(menu, moveOut, mapped
            ? _LW("app.dock.remove_mapping") : _LW("app.lua_stack.release"), L"\uF582");
    if (GetMenuItemCount(menu) > 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const POINT local{screen.x - bounds.left, screen.y - bounds.top};
    const auto authorItems = widgetEngine_ ? widgetEngine_->GetContextMenu(contentId,
        local.x, local.y, dock ? "dock" : "statusBar", true, nullptr, monitor) :
        std::vector<LuaWidgetMenuItem>{};
    std::vector<LuaWidgetMenuItem> authorActions;
    if (!AppendLuaWidgetContextMenuItems(menu, contentId, authorItems, authorActions))
    {
        ClearMenuIcons();
        DestroyMenu(menu);
        return;
    }

    const auto floatingCommand = AppendFloatingMenu(menu, contentId);
    if (!authorActions.empty() || floatingCommand) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const auto removesPlacement = [&](int previous, int requested, int available) {
        return !choices.empty() && !stack && (requested == 0 ||
            ((previous & available) != 0 && (requested & available) == 0));
    };
    if (HMENU range = CreatePopupMenu())
    {
        const int available = BarWidgetAvailableRoles(BarWidgetMonitors(dock));
        for (UINT i = 0; i < std::size(kBarMonitorRoleLabels); ++i)
        {
            const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(i));
            const auto flags = MF_STRING |
                (removesPlacement(placement.visibility, placement.visibility ^ bit, available) ||
                 snowdesktop::CanChangeBarItemMonitorVisibility(placement.visibility,
                    placement.visibility ^ bit, available) ? 0 : MF_GRAYED);
            const auto label = snowdesktop::BarMonitorVisibilityMenu::Label(i, (placement.visibility & bit) != 0);
            AppendMenuW(range, flags, firstRole + i, label.c_str());
        }
        const auto rangeCommand = reinterpret_cast<UINT_PTR>(range);
        if (AppendMenuW(menu, MF_POPUP, rangeCommand, _LW("settings.dock.monitor")))
            SetMenuItemIcon(menu, rangeCommand, snowdesktop::menu_fluent_glyphs::kBarDisplayScope, MenuIconFont::FluentRegular);
        else
            DestroyMenu(range);
    }
    const auto anchor = GetBarWidgetPopupAnchor(owner, monitor, screen, bounds);
    std::vector<std::unique_ptr<MenuIconEntry>> refreshIcons;
    const auto isScopeCommand = [](UINT command) {
        return command >= firstRole && command - firstRole < std::size(kBarMonitorRoleLabels);
    };
    const auto applyMenuCommand = [&](UINT command, std::vector<snowdesktop::modern_menu::Item>& items) {
        using MoveResult = snowdesktop::LuaStackSwitchMenu::MoveResult;
        const auto move = stackSwitch.Move(command, items, widgets_, currentIndex());
        if (move != MoveResult::Unhandled)
        {
            if (move == MoveResult::Moved) RequestLayoutSave();
            else snowdesktop::modern_menu::DismissActive();
            return true;
        }
        if (isScopeCommand(command))
        {
            const auto current = currentIndex();
            if (current >= widgets_.size()) return true;
            const int available = BarWidgetAvailableRoles(BarWidgetMonitors(dock));
            const int previous = widgets_[current].barPlacement.visibility;
            const int requested = previous ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(command - firstRole));
            if (removesPlacement(previous, requested, available)) return false;
            const bool changed = snowdesktop::CanChangeBarItemMonitorVisibility(previous, requested, available) &&
                (choices.empty() || AvailableBarChoice(widgets_[current], dock, requested,
                    widgetEngine_->CurrentBarChoice(contentId)).has_value());
            const int selection = changed ? requested : previous;
            snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
                if (!isScopeCommand(item.command)) return;
                const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(item.command - firstRole));
                item.label = snowdesktop::BarMonitorVisibilityMenu::Label(item.command - firstRole, (selection & bit) != 0);
                item.enabled = removesPlacement(selection, selection ^ bit, available) ||
                    snowdesktop::CanChangeBarItemMonitorVisibility(selection, selection ^ bit, available);
            });
            if (changed)
            {
                widgets_[current].barPlacement.visibility = selection;
                if (!dock) UpdateBarWidgetStatusOrder({}, nullptr);
                RequestLayoutSave();
                RefreshBarWidgetPresentation();
            }
            return true;
        }
        if (command < kContextLuaWidgetMenuFirst) return false;
        const auto actionIndex = static_cast<std::size_t>(command - kContextLuaWidgetMenuFirst);
        if (actionIndex >= authorActions.size() || !authorActions[actionIndex].keepOpen) return false;
        const auto selected = authorActions[actionIndex];
        const bool invoked = widgetEngine_ && sameContent() &&
            widgetEngine_->InvokeMenu(contentId, selected, &anchor);
        if (invoked && widgetEngine_ && sameContent())
        {
            const auto updated = widgetEngine_->GetContextMenu(contentId, local.x, local.y,
                dock ? "dock" : "statusBar", true, &selected, monitor);
            if (RefreshLuaWidgetContextMenuItems(contentId, authorItems, updated, authorActions, refreshIcons, items))
                return true;
        }
        snowdesktop::modern_menu::DismissActive();
        return true;
    };
    const bool fused = statusBar_ && owner == statusBar_->InteractionWindow(monitor) &&
        statusBar_->MergedStripBounds(monitor).has_value();
    const auto trackWidgetMenu = [&](const StatusBarMenuCommandHandler& keepBarCommand) {
        const auto keepOpen = [&](UINT choice, auto& items) {
            return (keepBarCommand && keepBarCommand(choice, items)) || applyMenuCommand(choice, items);
        };
        const auto prepare = [&](UINT submenu, auto& children) { stackSwitch.Prepare(submenu, children); };
        const auto configure = [&](auto& options) {
            if (fused && !IsRectEmpty(&bounds))
            {
                // A horizontally clipped widget still has its own top and bottom edges.
                options.anchorRect = {screen.x, bounds.top, screen.x, bounds.bottom};
                using snowdesktop::modern_menu::RootPlacement;
                options.rootPlacement = anchor.edge == DockPosition::Top
                    ? RootPlacement::BelowAnchorRect : RootPlacement::AboveAnchorRect;
            }
            // A scope toggle can hide the source surface during its own menu session.
            if (!controlHwnd_) return;
            options.zOrderOwner = controlHwnd_;
            options.topmost = options.topmost || (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        };
        std::function<void()> applyDockMenu;
        const UINT selected = dock || fused
            ? ShowDockItemContextMenu(menu, screen, owner, applyDockMenu, keepOpen, nullptr, prepare, configure)
            : ShowModernMenu(menu, screen, owner, false, false, nullptr,
                keepOpen, {}, {}, nullptr, {}, false, 0, 0, prepare, false, nullptr, configure);
        ClearMenuIcons();
        DestroyMenu(std::exchange(menu, nullptr));
        if (floatingCommand && floatingCommand(selected)) return 0u;
        if (applyDockMenu)
        {
            applyDockMenu();
            return 0u;
        }
        return selected;
    };
    UINT command = 0;
    if (!dock && !fused)
    {
        ShowStatusBarContextMenu(snowdesktop::StatusBarAction::Menu, owner, bounds, monitor,
            [this] { return !exitRequested_; }, {},
            [&](HMENU child, const StatusBarMenuCommandHandler& keepBarCommand) {
                AppendBarSettingsSubmenu(menu, child, AddWidgetSurface::StatusBar);
                const UINT selected = trackWidgetMenu(keepBarCommand);
                const bool componentCommand = (selected >= firstMode && selected <= hideCurrent) ||
                    (selected >= firstToggle && selected - firstToggle < choices.size()) ||
                    (selected >= firstChoice && selected - firstChoice < choices.size()) || selected == kContextWidgetInstanceSettings || selected == kContextWidgetEdit || selected == kContextWidgetDelete ||
                    selected == moveOut || selected == splitCurrent || isScopeCommand(selected) ||
                    stackSwitch.MemberForCommand(selected) ||
                    (selected >= kContextLuaWidgetMenuFirst && selected - kContextLuaWidgetMenuFirst < authorActions.size());
                if (!componentCommand) return selected;
                command = selected;
                return 0u;
            });
        if (menu) command = trackWidgetMenu({});
    }
    else
        command = trackWidgetMenu({});
    const auto current = currentIndex();
    if (current >= widgets_.size()) return;
    if (isScopeCommand(command))
    {
        const int mask = widgets_[current].barPlacement.visibility;
        const int next = mask ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(command - firstRole));
        if (sameContent() && removesPlacement(mask, next, BarWidgetAvailableRoles(BarWidgetMonitors(dock))))
            DeleteWidgetFromContextMenu(id, packageId, type, screen, placement.position);
        return;
    }
    if (command == moveOut)
        RemoveBarWidgetPlacement(id, {}, POINT{screen.x - virtualLeft_, screen.y - virtualTop_});
    else if (const auto* member = stackSwitch.MemberForCommand(command))
        SelectLuaStackMember(id, *member);
    else if (sameContent())
    {
        if (command == kContextWidgetEdit) ShowWidgetEditorHost(current);
        else if (command == kContextWidgetInstanceSettings && !modTarget.empty()) ShowSettingsWindow(snowdesktop::SettingsRoute::ForWidget(modTarget));
        else if (field && command >= firstMode && command <= follow && widgetEngine_)
        {
            if (BarRoleForMonitor(monitor) != role || (role == BarMonitorRole::First && command == follow) ||
                (command != follow && command - firstMode >= static_cast<UINT>(field->ChoiceCount()))) return;
            const auto key = snowdesktop::widget_runtime::MonitorStorageKey(
                snowdesktop::bar_readouts::ModeKey(*widgetEngine_, contentId, *field, dock), snowdesktop::bar_readouts::Role(role));
            const auto value = command == follow ? std::string("follow") : std::to_string(command - firstMode);
            const auto target = snowdesktop::bar_readouts::Owner(*widgetEngine_, contentId);
            if (!widgetEngine_->StoreWidgetPreferences(target, {{key, value}}, false))
            {
                MessageBeep(MB_ICONWARNING);
                return;
            }
            if (widgetSettingsService_ && widgetSettingsService_->Snapshot(target))
                (void)widgetSettingsService_->Load(target);
            RefreshBarWidgetPresentation();
        }
        else if (command >= firstToggle && command - firstToggle < choices.size() && widgetEngine_)
        {
            const auto& key = choices[command - firstToggle];
            const auto found = matching(key);
            if (found != widgets_.end())
            {
                const auto removeId = found->id;
                DeleteWidgetFromContextMenu(removeId, packageId, found->type, screen, found->barPlacement.position);
            }
            else
            {
                snowdesktop::component_preview::ApplySettings add;
                add.kind = snowdesktop::component_preview::ApplyKind::LuaScript;
                add.packageId = packageId;
                add.barPosition = placement.position;
                add.barChoice = key;
                // Keep a disjoint copy on another monitor intact. An explicit
                // add from this menu can fill the local role only.
                if (!AvailableBarChoice(widgets_[current], dock, placement.visibility, key))
                    add.barVisibility = BarMonitorRoleBit(role);
                else add.barVisibility = placement.visibility;
                WidgetEngine::GetWidgetDefaultSpan(packageId, add.columns, add.rows);
                ApplyWidgetPreviewSettings(screen, add);
            }
        }
        else if (command >= firstChoice && command - firstChoice < choices.size() && widgetEngine_)
        {
            auto& currentWidget = widgets_[current];
            const auto& key = choices[command - firstChoice];
            if (widgetEngine_->CurrentBarChoice(contentId) == key)
            {
                DeleteWidgetFromContextMenu(id, packageId, type, screen, placement.position);
                return;
            }
            if (!AvailableBarChoice(currentWidget, dock, currentWidget.barPlacement.visibility, key)) return;
            currentWidget.barPlacement.choice = key;
            if (!dock) UpdateBarWidgetStatusOrder({}, nullptr);
            widgetEngine_->RuntimeInvalidateHost(contentId);
            RequestLayoutSave();
            RefreshBarWidgetPresentation();
        }
        else if (command == splitCurrent && stack)
            ReleaseLuaStackMember(id, contentId);
        else if (command == kContextWidgetDelete || command == hideCurrent)
        {
            if (stack) RemoveLuaStackMember(id, screen, contentId);
            else DeleteWidgetFromContextMenu(id, packageId, type, screen, placement.position);
        }
        else if (widgetEngine_ && command >= kContextLuaWidgetMenuFirst &&
            command - kContextLuaWidgetMenuFirst < authorActions.size())
            widgetEngine_->InvokeMenu(contentId, authorActions[command - kContextLuaWidgetMenuFirst], &anchor);
    }
}

LuaWidgetBarPopupAnchor DesktopApp::GetBarWidgetPopupAnchor(HWND source, HMONITOR monitor,
    POINT screen, RECT bounds) const
{
    LuaWidgetBarPopupAnchor anchor{bounds,
        generalSettings_.statusBar.MonitorLayout(BarRoleForMonitor(monitor)).position, source};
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
    {
        anchor.edge = dock->Position();
        const RECT strip = dock->GetBounds();
        if (anchor.edge == DockPosition::Left || anchor.edge == DockPosition::Right)
        {
            anchor.bounds.left = strip.left;
            anchor.bounds.right = strip.right;
        }
        else
        {
            anchor.bounds.top = strip.top;
            anchor.bounds.bottom = strip.bottom;
        }
    }
    return anchor;
}

bool DesktopApp::RouteBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT screen,
    std::wstring_view hit, RECT bounds, RECT visibleBounds)
{
    using BarActivation = WidgetEngine::BarActivation;
    const auto invoke = [&](const std::wstring& id, BarActivation activation, std::wstring_view expectedContent = {}) {
        const auto index = FindWidgetIndexById(id);
        if (!widgetEngine_ || index >= widgets_.size()) return false;
        const auto* active = ResolveLuaWidgetContent(&widgets_[index]);
        if (!active || (!expectedContent.empty() && active->id != expectedContent)) return false;
        const std::wstring contentId = active->id;
        if (!widgetEngine_->GetBarPresentation(contentId) &&
            snowdesktop::widget_runtime::ShowsHostPlaceholder(
                widgetEngine_->GetWidgetHostState(contentId, active->packageId).kind))
        {
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForWidget(contentId));
            return true;
        }
        const auto monitor = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
        const bool dockWidget = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
        const auto anchor = GetBarWidgetPopupAnchor(source, monitor, screen, bounds);
        const int x = screen.x - bounds.left;
        const int y = screen.y - bounds.top;
        if (UseStatusReadout(*widgetEngine_, *active) &&
            (activation == BarActivation::Click || activation == BarActivation::Keyboard))
        {
            ActivateStatusBar(ReadoutAction(active->barPlacement.choice), source, bounds);
            return true;
        }
        if (widgetEngine_->InvokeWidgetBarAction(contentId, monitor, x, y, dockWidget, anchor, activation)) return true;
        return !dockWidget && widgetEngine_->OpenStatusBarWidgetPanel(contentId, anchor, monitor,
            GetDpiForWindow(source), activation == BarActivation::Keyboard);
    };
    constexpr WPARAM buttons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
    if (widgetEngine_ && message == WM_MOUSELEAVE)
    {
        if (luaStackIndicator_.dockAnchor && luaStackIndicator_.dockAnchor->owner == source &&
            luaStackIndicator_.pressedMember.empty())
        {
            POINT pointer{};
            if (snowdesktop::private_pointer::CursorPosition(&pointer))
            {
                pointer.x -= virtualLeft_;
                pointer.y -= virtualTop_;
                if (!PtInRect(&luaStackIndicator_.dockAnchor->bounds, pointer) &&
                    !PtInRect(&luaStackIndicator_.bounds, pointer) && !PtInRect(&luaStackIndicator_.bridge, pointer))
                    HideLuaStackIndicator();
            }
        }
        widgetEngine_->UpdateBarInteractionHover(source);
        return false;
    }
    if (widgetEngine_ && message == WM_MOUSEMOVE && !(keys & buttons) && barWidgetPointer_.id.empty())
    {
        const auto index = hit.empty() ? widgets_.size() : FindWidgetIndexById(std::wstring(hit));
        const auto* active = index < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[index]) : nullptr;
        const bool dock = active && snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
        const bool stack = dock && widgets_[index].type == DesktopWidgetType::LuaStack && !IsRectEmpty(&visibleBounds);
        const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
        if (!stack && luaStackIndicator_.dockAnchor && luaStackIndicator_.dockAnchor->owner == source &&
            luaStackIndicator_.pressedMember.empty() && !PtInRect(&luaStackIndicator_.bounds, desktop) &&
            !PtInRect(&luaStackIndicator_.bridge, desktop))
            HideLuaStackIndicator();
        if (active)
        {
            const std::wstring contentId = active->id;
            const HMONITOR monitor = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
            if (stack)
                UpdateLuaStackIndicator(desktop, hit,
                    GetBarWidgetPopupAnchor(source, monitor, screen, visibleBounds));
            widgetEngine_->UpdateBarInteractionHover(source, contentId,
                monitor, screen.x - bounds.left, screen.y - bounds.top, dock);
        }
        else widgetEngine_->UpdateBarInteractionHover(source);
        return false;
    }
    if (message == WM_MOUSEWHEEL && !hit.empty() && barWidgetPointer_.id.empty() &&
        !(GET_KEYSTATE_WPARAM(keys) & (buttons | MK_SHIFT | MK_CONTROL)) &&
        !snowdesktop::touch_input::panHorizontal.value_or(false))
    {
        const std::wstring id(hit);
        const auto index = FindWidgetIndexById(id);
        if (index < widgets_.size() && widgets_[index].type == DesktopWidgetType::LuaStack &&
            snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position))
            return ScrollLuaWidgetStack(id, GET_WHEEL_DELTA_WPARAM(keys));
    }
    if (message == WM_KEYDOWN && keys == VK_RETURN && !hit.empty() && widgetEngine_)
        return invoke(std::wstring(hit), BarActivation::Keyboard);
    const bool leftPress = message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK;
    const bool dismissPress = leftPress || message == WM_MBUTTONDOWN || message == WM_RBUTTONDOWN;
    if (dismissPress && widgetEngine_ && !hit.empty())
    {
        const auto index = FindWidgetIndexById(std::wstring(hit));
        const auto* active = index < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[index]) : nullptr;
        if (active)
        {
            const bool dockWidget = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
            widgetEngine_->DismissExpandedSelectsAt(active->id, dockWidget ? "dock" : "statusBar",
                screen.x - bounds.left, screen.y - bounds.top, 1,
                MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST));
        }
        else widgetEngine_->DismissExpandedSelects();
    }
    if (message == WM_RBUTTONDOWN && !hit.empty()) return true;
    if (barWidgetPointer_.window == source &&
        (leftPress || message == WM_MBUTTONDOWN || message == WM_RBUTTONUP)) return true;
    if (message == WM_RBUTTONUP && !hit.empty())
    {
        ShowBarWidgetMenu(std::wstring(hit), source, screen, bounds);
        return true;
    }
    if (leftPress || message == WM_MBUTTONDOWN)
    {
        const auto previousClick = std::exchange(lastBarWidgetClick_, {});
        if (hit.empty()) return false;
        if (!barWidgetPointer_.id.empty()) return true;
        if (mouseDown_ || dragSession_.HasContext() || widgetAction_ != WidgetAction::None) return false;
        const auto index = FindWidgetIndexById(std::wstring(hit));
        const auto* active = index < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[index]) : nullptr;
        if (!active) return false;
        const std::wstring contentId = active->id;
        snowdesktop::private_pointer::SetPointerCapture(source);
        if (snowdesktop::private_pointer::Capture() != source) return false;
        if (snowdesktop::private_pointer::Active()) snowdesktop::private_pointer::SetInputFocus(source);
        const auto pressTime = static_cast<DWORD>(GetMessageTime());
        const UINT mask = leftPress ? MK_LBUTTON : MK_MBUTTON;
        barWidgetPointer_ = {std::wstring(hit), source, screen, mask, false, screen, contentId};
        barWidgetPointer_.pressTime = pressTime;
        // A native double-click can span different items within one bar window.
        barWidgetPointer_.doubleClick = message == WM_LBUTTONDBLCLK &&
            previousClick.window == source && previousClick.id == hit &&
            previousClick.contentId == contentId && pressTime - previousClick.pressTime <= GetDoubleClickTime();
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
        {
            barWidgetPointer_.dragging = true;
            DismissPopupsForDrag();
            if (!barWidgetPointer_.dragging || barWidgetPointer_.window != source) return true;
            if (widgetEngine_) widgetEngine_->UpdateBarInteractionHover(source);
            RevealDesktopIconsForDrag();
            UpdateDesktopStackStorageDrag();
            const auto owner = FindWidgetIndexById(barWidgetPointer_.id);
            if (owner < widgets_.size() && widgets_[owner].type == DesktopWidgetType::LuaStack &&
                snowdesktop::IsDockWidgetPosition(widgets_[owner].barPlacement.position) &&
                !ResolveBarWidgetDesktopSpan(widgets_[owner]))
            {
                // A stack with no shared desktop size returns its front member.
                // Dock reordering continues to use the whole stack.
                auto& desktopDrag = barWidgetPointer_.desktopMemberDrag;
                if (desktopDrag.Begin(widgets_, owner))
                {
                    const auto memberIndex = desktopDrag.MemberIndex(widgets_);
                    if (memberIndex >= widgets_.size() || widgets_[memberIndex].id != barWidgetPointer_.contentId)
                        desktopDrag.Reset();
                }
            }
            InvalidateDragStaticScene();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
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
        const auto& draggedId = barWidgetPointer_.DraggedId();
        const auto* member = barWidgetPointer_.Member();
        const auto target = dropping ? FindBarWidgetDropTarget(draggedId, desktop, member,
            nullptr, IsPointOccludedByOpenPopup(desktop)) : std::nullopt;
        const auto* desktopMember = barWidgetPointer_.DesktopMember();
        const auto& desktopId = barWidgetPointer_.DesktopDraggedId();
        const auto cell = dropping && !target
            ? FindBarWidgetDesktopDropCell(desktopId, desktop, desktopMember != nullptr) : std::nullopt;
        const bool nativeDrop = dropping && !target && CanDropBarWidgetOnNativeDesktop(screen);
        const auto desktopIndex = FindWidgetIndexById(desktopId);
        const bool unmap = (nativeDrop || cell) && DockReturnAnchor(widgets_, desktopIndex, desktopMember != nullptr);
        const bool returnStack = !desktopMember && desktopIndex < widgets_.size() &&
            widgets_[desktopIndex].type == DesktopWidgetType::LuaStack;
        const auto desktopStack = nativeDrop && !unmap ? NativeWidgetStackTarget(barWidgetPointer_.id, screen, desktopMember) :
            cell && !unmap ? FindBarWidgetDesktopStackTarget(desktopId, desktop, desktopMember) : std::wstring{};
        SetBarWidgetDesktopDropPreview({});
        SetNativeWidgetDropPreview();
        PreviewDockStackMemberRemoval(nullptr);
        const auto drag = std::exchange(barWidgetPointer_, {});
        const bool revealed = StopBarWidgetRevealTracking();
        SetBarWidgetDropTarget({});
        if (drag.dragging)
        {
            SetDesktopStackStorageDrag(false);
            SetPageNavHotEdgeHover(0);
            navAutoFlipDir_ = 0;
            navAutoFlipTick_ = 0;
            bool committed = false;
            if (dropping)
            {
                if (target)
                {
                    const auto current = FindWidgetIndexById(drag.id);
                    if (current < widgets_.size())
                    {
                        const bool cross = snowdesktop::IsDockWidgetPosition(widgets_[current].barPlacement.position) !=
                            snowdesktop::IsDockWidgetPosition(target->position);
                        if (cross)
                        {
                            if (snowdesktop::private_pointer::Capture() == source)
                                snowdesktop::private_pointer::ReleasePointerCapture();
                            committed = DropDesktopWidgetOnBar(*target, screen, drag.Member(), true);
                        }
                        else committed = CommitBarWidgetDrop(drag.DraggedId(), *target, drag.Member(), {}, true);
                    }
                }
                else if (!desktopStack.empty())
                {
                    const auto sourceIndex = FindWidgetIndexById(drag.id);
                    const auto targetIndex = FindWidgetIndexById(desktopStack);
                    const bool wasOnStatusBar = sourceIndex < widgets_.size() &&
                        widgets_[sourceIndex].barPlacement.OnBar() &&
                        !snowdesktop::IsDockWidgetPosition(widgets_[sourceIndex].barPlacement.position);
                    committed = CommitLuaWidgetStack(sourceIndex, targetIndex, drag.DesktopMember());
                    if (committed)
                    {
                        const auto moved = FindWidgetIndexById(drag.id);
                        if (wasOnStatusBar && (moved >= widgets_.size() || !widgets_[moved].barPlacement.OnBar()))
                            UpdateBarWidgetStatusOrder(drag.id, nullptr);
                        RefreshBarWidgetPresentation();
                    }
                }
                else if (unmap)
                    committed = RemoveBarWidgetPlacement(drag.DesktopDraggedId(), {}, {}, drag.DesktopMember() != nullptr);
                else if (nativeDrop && returnStack)
                    committed = RemoveBarWidgetPlacement(drag.id, {}, desktop);
                else if (nativeDrop)
                    committed = MoveWidgetToNativeDesktop(drag.id, screen, drag.DesktopMember());
                else if (cell) committed = drag.DesktopMember() ? CommitLuaStackMemberDrag(*cell, drag.DesktopMember()) :
                    RemoveBarWidgetPlacement(drag.id, cell);
            }
            if (revealed && !committed) RefreshBarWidgetPresentation();
            RestoreDesktopAfterBarWidgetDrag();
            QueueDragPageCleanup();
            InvalidateDragStaticScene();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        HideDragHintWindow();
        if (snowdesktop::private_pointer::Capture() == source) snowdesktop::private_pointer::ReleasePointerCapture();
        if (!drag.dragging && message == WM_LBUTTONUP && hit == drag.id && widgetEngine_)
        {
            if (!drag.doubleClick) lastBarWidgetClick_ = {source, drag.id, drag.contentId, drag.pressTime};
            invoke(drag.id, drag.doubleClick ? BarActivation::DoubleClick : BarActivation::Click, drag.contentId);
        }
        else if (!drag.dragging && widgetEngine_ && (message != release || hit != drag.id))
            widgetEngine_->UpdateBarInteractionHover(source);
        return true;
    }
    return message == WM_LBUTTONUP || message == WM_MBUTTONUP;
}

bool DesktopApp::CanDropBarWidgetOnNativeDesktop(POINT screen) const
{
    const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
    return !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled && nativeWidgets_ &&
        !IsOtherApplicationAtPoint(screen) &&
        !GetDockContainerAtPoint(desktop) && !(statusBar_ && statusBar_->ContainsPoint(screen)) &&
        !IsPointOccludedByOpenPopup(desktop) && MonitorFromPoint(screen, MONITOR_DEFAULTTONULL);
}

void DesktopApp::UpdateBarWidgetPointerDrop()
{
    if (!barWidgetPointer_.dragging) return;
    const auto previewRemoval = [this](const snowdesktop::lua_stack::MemberDrag* member) {
        snowdesktop::lua_stack::MemberDrag implicit;
        if (!member && barWidgetDrop_ && barWidgetDrop_->memberOwnerId == barWidgetPointer_.id &&
            implicit.Begin(widgets_, FindWidgetIndexById(barWidgetPointer_.id)))
            member = &implicit;
        PreviewDockStackMemberRemoval(member);
    };
    const auto& screen = barWidgetPointer_.lastPoint;
    const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
    lastMousePoint_ = desktop;
    if (!customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled && nativeWidgets_)
    {
        // A bar widget has a real destination on the Windows desktop.
        // Keep page creation, navigation and the temporary software desktop out of this drag.
        const auto* member = barWidgetPointer_.Member();
        snowdesktop::BarWidgetDropCapabilities guides;
        auto target = FindBarWidgetDropTarget(barWidgetPointer_.DraggedId(), desktop, member,
            &guides, IsPointOccludedByOpenPopup(desktop));
        SetBarWidgetDropTarget(std::move(target), guides);
        const auto* desktopMember = barWidgetPointer_.DesktopMember();
        const bool nativeDrop = !barWidgetDrop_ && CanDropBarWidgetOnNativeDesktop(screen);
        previewRemoval(member ? member : (nativeDrop ? desktopMember : nullptr));
        RECT preview{};
        std::wstring stack;
        if (barWidgetDrop_) ShowBarWidgetDropHint(desktop);
        else if (nativeDrop)
        {
            const auto index = FindWidgetIndexById(barWidgetPointer_.DesktopDraggedId());
            if (const auto* anchor = DockReturnAnchor(widgets_, index, desktopMember != nullptr))
            {
                const auto& card = ResolveLuaWidgetFrameOwner(*anchor);
                SetNativeWidgetDropPreview(nativeWidgets_->Bounds(card.id).value_or(RECT{}), false);
                const bool dock = snowdesktop::IsDockWidgetPosition(anchor->barPlacement.position);
                ShowDragHintWindowScreen(screen, dock ? _LW("core.drag.remove_dock_map") :
                    _LW("core.drag.remove_status_map"), false);
                return;
            }
            stack = NativeWidgetStackTarget(barWidgetPointer_.id, screen, desktopMember);
            if (!stack.empty()) preview = nativeWidgets_->Bounds(stack).value_or(RECT{});
            else MoveWidgetToNativeDesktop(barWidgetPointer_.id, screen, desktopMember, false, &preview);
            if (!IsRectEmpty(&preview))
                ShowDragHintWindowScreen(screen, _LW(stack.empty() ? "core.drag.move_widget" :
                    "core.drag.lua_stack_hint"), !stack.empty());
            else HideDragHintWindow();
        }
        else HideDragHintWindow();
        SetNativeWidgetDropPreview(preview, !stack.empty());
        return;
    }
    SetNativeWidgetDropPreview();
    RevealSoftwareDesktopForDockDrag(desktop);
    if (!barWidgetPointer_.dragging) return;
    const bool overCreationEdge = UpdateDragPageCreationHover(desktop);
    const bool popupOccludes = IsPointOccludedByOpenPopup(desktop);
    if (!overCreationEdge)
    {
        if (!popupOccludes && CanMoveBarWidgetToDesktopPage())
            UpdateWidgetDragPageNavigation(desktop);
        else
        {
            SetPageNavHotEdgeHover(0);
            navAutoFlipDir_ = 0;
            navAutoFlipTick_ = 0;
        }
    }
    if (!barWidgetPointer_.dragging) return;
    const auto& id = barWidgetPointer_.DraggedId();
    const auto* member = barWidgetPointer_.Member();
    snowdesktop::BarWidgetDropCapabilities guides;
    auto target = FindBarWidgetDropTarget(id, desktop, member, &guides, popupOccludes);
    SetBarWidgetDropTarget(std::move(target), guides);
    const auto* desktopMember = barWidgetPointer_.DesktopMember();
    const auto& desktopId = barWidgetPointer_.DesktopDraggedId();
    const auto cell = barWidgetDrop_ ? std::nullopt : FindBarWidgetDesktopDropCell(desktopId, desktop, desktopMember != nullptr);
    previewRemoval(member ? member : (cell ? desktopMember : nullptr));
    SetBarWidgetDesktopDropPreview(cell,
        cell ? FindBarWidgetDesktopStackTarget(desktopId, desktop, desktopMember) : std::wstring{}, true);
    if (barWidgetPointer_.dragging) ShowBarWidgetDropHint(desktop);
}

void DesktopApp::PreviewDockStackMemberRemoval(const snowdesktop::lua_stack::MemberDrag* removal)
{
    auto& preview = barWidgetPointer_.retainedStackMemberId;
    if (preview.has_value() == (removal != nullptr)) return;
    if (!removal)
    {
        const bool changed = !preview->empty();
        preview.reset();
        if (changed) QueueBarWidgetRefresh(barWidgetPointer_.contentId, true);
        return;
    }

    preview.emplace();
    const auto remaining = removal->PreviewMemberIndex(widgets_);
    if (remaining >= widgets_.size()) return;
    const auto owner = barWidgetPointer_.id;
    const auto id = widgets_[remaining].id;
    if (!CanDockLuaWidget(widgets_[remaining]) || !barWidgetPointer_.dragging ||
        barWidgetPointer_.id != owner || !preview) return;
    *preview = id;
    QueueBarWidgetRefresh(id, true);
}

void DesktopApp::RestoreDesktopAfterBarWidgetDrag()
{
    RestoreDesktopIconsAfterDrag();
    RestoreDesktopAfterDockDrag();
    POINT hover{};
    lastMousePoint_ = TryGetDesktopHoverPointFromCursor(hover) ? hover : POINT{LONG_MIN, LONG_MIN};
    UpdateWidgetHoverExpansion(lastMousePoint_);
}

bool DesktopApp::RouteDockBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT desktop)
{
    const POINT screen{desktop.x + virtualLeft_, desktop.y + virtualTop_};
    const auto* dock = GetDockContainerAtPoint(desktop);
    if (message == WM_LBUTTONDOWN && dock && dock->GameModeMaskContains(desktop))
    {
        if (widgetEngine_) widgetEngine_->DismissExpandedSelects();
        ExitGameMode();
        return true;
    }
    if (dock)
        if (auto hit = dock->WidgetAtPoint(desktop))
        {
            OffsetRect(&hit->contentBounds, virtualLeft_, virtualTop_);
            OffsetRect(&hit->bounds, virtualLeft_, virtualTop_);
            return RouteBarWidgetPointer(source, message, keys, screen, hit->id, hit->contentBounds, hit->bounds);
        }
    return RouteBarWidgetPointer(source, message, keys, screen, {}, {});
}
