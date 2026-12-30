#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "app/widgets/lua_floating_windows.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "ui/input/text_input_window.h"
#include "settings/settings_window.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_stack_indicator.h"
#include "app_control_runtime.h"
#include "platform/control/control_elements.h"
#include "system/panel/system_panel.h"
#include "ui/menu/menu_control_snapshot.h"
#include "widget/view/widget_accessibility_snapshot.h"
#include "app/popup/categorized_popup_scope.h"
#include <cmath>
#include <algorithm>
#include <optional>
#include <unordered_set>

namespace
{
using namespace snowdesktop::control;
std::string Key(const std::wstring& value) { return ElementKey(WideToUtf8(value)); }
std::string ItemKey(Item& item)
{
    if (const auto* icon = dynamic_cast<DesktopIcon*>(&item); icon && icon->GetDesktopItem())
        return "desktop/" + Key(icon->GetDesktopItem()->layoutKey);
    if (const auto* widget = dynamic_cast<Widget*>(&item); widget && widget->GetWidgetData())
        return "widget/" + Key(widget->GetWidgetData()->id);
    if (const auto* entry = dynamic_cast<DockEntryItem*>(&item)) return "entry/" + Key(entry->GetReference());
    if (const auto* running = dynamic_cast<DockRunningItem*>(&item)) return "running/" + Key(running->GetIdentityKey());
    return "path/" + Key(item.GetPath()) + "/" + Key(item.GetTitle());
}
RECT ViewBounds(const snowdesktop::widget_runtime::ViewRect& value, POINT origin)
{
    const double left = origin.x + static_cast<double>(value.x), top = origin.y + static_cast<double>(value.y);
    const double right = left + value.width, bottom = top + value.height;
    for (const double number : {left, top, right, bottom})
        if (!std::isfinite(number) || std::abs(number) > 1000000) return {};
    return {static_cast<LONG>(std::floor(left)), static_cast<LONG>(std::floor(top)),
        static_cast<LONG>(std::ceil(right)), static_cast<LONG>(std::ceil(bottom))};
}
}

snowdesktop::control::ElementSnapshot DesktopApp::ApplicationControlElements()
{
    using namespace snowdesktop::control;
    ElementSnapshot result;
    result.coveredSurfaces = {"desktop-items", "native-widget-frames", "native-widget-members",
        "native-widget-search", "native-widget-buttons-tabs-and-details", "dock-items", "dock-widget", "status-bar-widget", "stack-indicator", "quick-navigation", "lua-accessibility", "modern-menus"};
    result.coveredSurfaces.push_back("status-bar-metric");
    result.coveredSurfaces.push_back("status-bar-show-desktop");
    result.coveredSurfaces.push_back("status-bar-control-center");
    result.coveredSurfaces.push_back("status-bar-input-method");
    result.coveredSurfaces.push_back("status-bar-input-mode");
    result.coveredSurfaces.push_back("input-method-panel");
    result.coveredSurfaces.push_back("calendar-panel");
    result.coveredSurfaces.push_back("status-bar-tray");
    result.coveredSurfaces.push_back("status-bar-tray-icon");
    result.coveredSurfaces.push_back("tray-panel");
    result.coveredSurfaces.push_back("tray-panel-icon");
    result.pendingSurfaces = {"native-search-result-extra-controls", "popup-extra-controls", "other-status-bar-and-system-controls",
        "legacy-system-menus", "settings-floating-popups", "system-dialogs-and-external-applications"};
    const auto screen = [&](RECT rect) { OffsetRect(&rect, virtualLeft_, virtualTop_); return rect; };
    const RECT desktop = screen({0, 0, virtualWidth_, virtualHeight_});
    const auto add = [&](std::string id, std::string parent, std::string surface, std::string role,
        std::wstring name, RECT rect, RECT clip, HWND window, std::vector<std::string> actions) -> Element& {
        Element element;
        element.id = std::move(id); element.parent = std::move(parent); element.surface = std::move(surface);
        element.role = std::move(role); element.name = WideToUtf8(name); element.bounds = screen(rect);
        element.clip = screen(clip); element.window = window; element.actions = std::move(actions);
        element.visible = IsWindowVisible(window) != FALSE;
        result.elements.push_back(std::move(element)); return result.elements.back();
    };
    if (generalSettings_.softwareDesktopEnabled && customDesktopVisible_)
    {
        for (const auto& page : gridPages_)
            add("desktop/" + Key(page.id), {}, "desktop", "pane", L"Desktop", page.bounds, page.bounds,
                hwnd_, {"hover", "contextMenu", "drop"});
        for (const auto& item : items_oo_)
        {
            if (const auto* icon = dynamic_cast<DesktopIcon*>(item.get()))
            {
                if (desktopIconsHidden_ && (!icon->GetDesktopItem() ||
                    !IsRetainedLargeIcon(*icon->GetDesktopItem()))) continue;
                auto& element = add("item/" + ItemKey(*item), {}, "desktop", "item", item->GetTitle(),
                    item->GetBounds(), {0, 0, virtualWidth_, virtualHeight_}, hwnd_,
                    {"click", "doubleClick", "contextMenu", "hover", "drag", "drop"});
                element.selected = item->IsSelected();
            }
        }
    }
    const bool windowsStorage = NativeStorageActive() && nativeWidgets_;
    const bool inlinePreview = folderPreview_ && folderPreview_->inlineBounds;
    HWND popupWindow = inlinePreview ? nullptr : floatingPopupHwnd_;
    RECT inlineFrame{};
    if ((generalSettings_.softwareDesktopEnabled && customDesktopVisible_) || windowsStorage)
    {
        for (const auto& container : containers_)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(container.get());
            if (!widget || !widget->GetWidgetData() ||
                (IsGroupedWidget(*widget->GetWidgetData()) && !IsPresentedStackStorage(*widget->GetWidgetData()))) continue;
            if (!windowsStorage && desktopIconsHidden_ && !IsRetainedContainer(widget)) continue;
            const auto* data = widget->GetWidgetData();
            if (windowsStorage && (!data->IsProjectedStorage() ||
                (data->HasCollectionRenderer() && !widget->UsesNativeDragPresentation()))) continue;
            const auto stack = windowsStorage ? snowdesktop::lua_stack::Owner(widgets_, data->id) : widgets_.size();
            const auto& owner = stack < widgets_.size() ? widgets_[stack] : *data;
            const std::string surface = windowsStorage ? "native-desktop-widget" : "widget";
            const std::string root = surface + "/" + Key(owner.id);
            const RECT frame = widget->GetFrameRect();
            const auto window = widget->IsPopupHosted() && IsWindow(floatingPopupHwnd_) ? floatingPopupHwnd_ :
                windowsStorage ? nativeWidgets_->WindowFor(owner.id) : hwnd_;
            if (windowsStorage && (!window || IsRectEmpty(&frame) || !IsWindowVisible(window))) continue;
            auto& parent = add(root, {}, surface, "group", widget->GetTitle(), frame, frame, window,
                {"hover", "contextMenu", "scroll", "drop"});
            parent.widgetId = data->id; parent.selected = data->selected; parent.expanded = !widget->IsCollapsed();
            if (windowsStorage)
            {
                parent.nativeControlKey = WideToUtf8(data->id);
                parent.actions.push_back("click");
                parent.actions.push_back("doubleClick");
            }
            const bool previewActive = GetInlineFolderPreviewData(*data) != nullptr;
            const bool previewHosted = previewActive || inactiveInlineFolderPreviews_.contains(data->id);
            if (previewActive)
            {
                popupWindow = window;
                inlineFrame = frame;
            }
            if (previewHosted)
            {
                const auto title = widget->GetTitleRect();
                if (!IsRectEmpty(&title))
                {
                    auto& exit = add(root + "/preview-exit", root, surface, "button",
                        _LW("app.folderPreview.title"), title, frame, window, {"click", "hover"});
                    exit.widgetId = data->id;
                    exit.nativeControlKey = "preview-exit";
                }
            }
            for (const auto& control : widget->GetControlRegions())
            {
                if (previewHosted && control.hit != WidgetHit::ResizeHandle &&
                    control.hit != WidgetHit::CollapseToggleBtn && control.hit != WidgetHit::ListToggleBtn &&
                    control.hit != WidgetHit::DateHeaderToggleBtn && control.hit != WidgetHit::OpenFolderBtn) continue;
                std::vector<std::string> actions{"click", "hover"};
                if (control.hit == WidgetHit::MoveHandle) actions = {"drag", "hover", "contextMenu"};
                if (control.hit == WidgetHit::ResizeHandle || control.role == "separator") actions = {"drag", "hover"};
                auto& child = add(root + "/" + Key(control.key), root, surface, control.role, control.name,
                    control.bounds, frame, window, std::move(actions));
                child.widgetId = data->id; child.nativeControlKey = WideToUtf8(control.key);
                child.checked = control.checked; child.selected = control.selected;
                if (control.hit == WidgetHit::SearchBox)
                {
                    auto* scrolling = dynamic_cast<ScrollingItemWidget*>(widget);
                    if (!scrolling) continue;
                    child.actions.push_back("setValue"); child.backend = ElementBackend::WidgetSearch;
                    child.value = WideToUtf8(scrolling->GetSearchText()); child.focused = scrolling->IsSearchFocused();
                }
            }
            std::unordered_map<std::string, unsigned> occurrences;
            for (const auto& slot : widget->GetSlots())
            {
                auto* item = slot->GetItem(); if (!item) continue;
                const auto key = ItemKey(*item);
                const auto ordinal = occurrences[key]++;
                auto& child = add(root + "/member/" + key + "/" + std::to_string(ordinal), root, surface, "item",
                    item->GetTitle(), slot->GetBounds(), widget->GetContentViewportRect(), window,
                    {"click", "doubleClick", "contextMenu", "hover", "drag", "drop"});
                // A collapsed container can retain its last expanded slots.
                // Keep their identities, but expose only the rendered area.
                RECT clipped{}, visible{};
                const auto screenFrame = screen(frame);
                const bool intersects = IntersectRect(&clipped, &screenFrame, &child.clip) != FALSE;
                child.clip = clipped;
                child.visible = !previewHosted && child.visible && intersects && IntersectRect(&visible, &child.bounds, &clipped);
                child.selected = item->IsSelected(); child.widgetId = data->id;
            }
        }
    }
    // Popup content is painted with a separate projection of the native
    // storage model. Desktop member slots retain their desktop geometry and
    // cannot stand in for these hit targets.
    if (const auto* popup = GetOpenPopupWidget(); popup &&
        IsCollectionPopupInteractive() && !popupAnimation_.IsAnimating() && IsWindow(popupWindow) && !UsesCollectionPopupFan(*popup))
    {
        const auto firstPopupElement = result.elements.size();
        const auto root = "popup/" + Key(popup->id);
        ScrollingItemWidget* view = nullptr;
        if (dockFolderPopupOpen_) view = dockFolderPopupContainer_.get();
        else for (const auto& container : containers_)
            if (auto* candidate = dynamic_cast<ScrollingItemWidget*>(container.get()); candidate && candidate->GetWidgetData() == popup)
            { view = candidate; break; }
        // Save the current projection before the shared popup geometry helpers
        // prepare categorized/group views. The query must not leave a desktop
        // frame projected into the popup after it returns.
        std::optional<CategorizedPopupScope> projection;
        if (view) projection.emplace(view, view->GetLayoutFrameRect());
        const RECT frame = GetCollectionPopupRect(*popup);
        if (view) { const RECT projected = GetCategorizedPopupFrame(frame); view->SetPopupFrame(&projected); }
        auto& parent = add(root, {}, "popup", "pane", popup->title, frame, frame,
            popupWindow, {"hover", "scroll", "contextMenu", "drop"});
        parent.widgetId = popup->id; parent.expanded = true;
        const bool group = IsGroupWidgetType(popup->type);
        if (view && UsesCategorizedPopupControls(*popup))
        {
            const RECT controls = group || popup->dateHeaders
                ? view->GetLayoutFrameRect() : GetCollectionPopupControlsRect(frame);
            for (const auto& control : view->GetControlRegions())
            {
                if (control.hit == WidgetHit::MoveHandle || control.hit == WidgetHit::ResizeHandle ||
                    control.hit == WidgetHit::CollapseToggleBtn) continue;
                RECT clipped{};
                if (!IntersectRect(&clipped, &controls, &control.bounds)) continue;
                auto& child = add(root + "/" + Key(control.key), root, "popup", control.role,
                    control.name, control.bounds, controls, popupWindow,
                    control.role == "separator" ? std::vector<std::string>{"drag", "hover"} : std::vector<std::string>{"click", "hover"});
                child.widgetId = popup->id; child.nativeControlKey = WideToUtf8(control.key);
                child.checked = control.checked; child.selected = control.selected;
                if (control.hit == WidgetHit::SearchBox)
                { child.value = WideToUtf8(view->GetSearchText()); child.focused = view->IsSearchFocused(); }
            }
            if (group)
            {
                std::unordered_map<std::string, unsigned> occurrences;
                for (const auto& slot : view->GetSlots())
                {
                    auto* item = slot->GetItem(); if (!item) continue;
                    const auto key = ItemKey(*item);
                    auto& child = add(root + "/member/" + key + "/" + std::to_string(occurrences[key]++), root,
                        "popup", "item", item->GetTitle(), slot->GetBounds(), view->GetContentViewportRect(),
                        popupWindow, {"click", "doubleClick", "contextMenu", "hover", "drag", "drop"});
                    child.widgetId = popup->id; child.selected = item->IsSelected();
                }
            }
        }
        if (!group)
        {
            const auto& keys = GetPopupItemKeysView(*popup);
            const RECT viewport = GetCollectionPopupContentRect(frame);
            std::unordered_map<std::string, unsigned> occurrences;
            for (std::size_t index = 0; index < GetPopupItemCount(*popup); ++index)
            {
                std::wstring identity, title;
                bool selected = false;
                if (popup->type == DesktopWidgetType::FolderMapping)
                {
                    const auto entryIndex = GetPopupFolderEntryIndex(*popup, index);
                    if (entryIndex >= popup->folderEntries.size()) continue;
                    const auto& entry = popup->folderEntries[entryIndex];
                    identity = entry.fullPath; title = entry.DisplayName(); selected = entry.selected;
                }
                else
                {
                    if (index >= keys.size()) continue;
                    const auto itemIndex = FindItemIndexByKey(keys[index]);
                    if (itemIndex >= items_.size()) continue;
                    const auto& item = items_[itemIndex];
                    identity = item.layoutKey; title = item.name; selected = item.selected;
                }
                const auto key = Key(identity);
                auto& child = add(root + "/member/" + key + "/" + std::to_string(occurrences[key]++), root,
                    "popup", "item", title, GetCollectionPopupItemRect(frame, index), viewport,
                    popupWindow, {"click", "doubleClick", "contextMenu", "hover", "drag", "drop"});
                child.widgetId = popup->id; child.selected = selected;
            }
        }
        if (dockFolderPopupOpen_)
        {
            auto& sort = add(root + "/sort", root, "popup", "button", _LW("app.menu.sort_by"),
                GetDockFolderPopupSortButtonRect(frame), frame, popupWindow, {"click", "hover"});
            sort.nativeControlKey = "sort"; sort.widgetId = popup->id;
        }
        if (inlinePreview)
        {
            const auto visibleFrame = screen(inlineFrame);
            for (size_t i = firstPopupElement; i < result.elements.size(); ++i)
            {
                auto& element = result.elements[i];
                RECT clipped{}, visible{};
                element.visible = element.visible && IntersectRect(&clipped, &element.clip, &visibleFrame) &&
                    IntersectRect(&visible, &element.bounds, &clipped);
                element.clip = clipped;
            }
        }
        result.coveredSurfaces.push_back("native-storage-popup");
    }
    const auto barWidget = [&](const std::wstring& id, HWND window, RECT frame,
                               const std::string& root, bool dock, std::wstring_view reading = {}) {
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) return;
        const auto* active = dock ? ResolveDockWidgetContent(widgets_[index]) : ResolveLuaWidgetContent(&widgets_[index]);
        if (!active) return;
        auto& element = add(root + "/widget/" + Key(id), root.starts_with("dock/") ? root : "",
            dock ? "dock-widget" : "status-bar-widget", "button", active->title, frame, frame, window,
            {"hover", "click", "doubleClick", "contextMenu", "scroll", "drag", "drop"});
        element.widgetId = active->id;
        element.nativeControlKey = WideToUtf8(active->id);
        if (!reading.empty()) element.value = WideToUtf8(std::wstring(reading));
    };
    size_t trayIconIndex = 0;
    if (statusBar_)
        for (const auto& target : statusBar_->PrivatePointerTargets())
        {
            MONITORINFOEXW monitor{}; monitor.cbSize = sizeof(monitor);
            if (!GetMonitorInfoW(MonitorFromWindow(target.window, MONITOR_DEFAULTTONULL), &monitor)) continue;
            auto frame = target.screen;
            OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            const auto root = "status-bar/" + Key(monitor.szDevice);
            if (!target.widgetId.empty())
                barWidget(target.widgetId, target.window, frame, root, target.dock, target.value);
            else if (target.trayIcon)
                add(root + "/tray-icon/" + std::to_string(trayIconIndex++), {}, "status-bar-tray-icon",
                    "item", _LW("statusBar.tray"), frame, frame, target.window, {"drag"});
            else if (target.action == snowdesktop::StatusBarAction::Tray)
                add(root + "/tray", {}, "status-bar-tray", "button", _LW("statusBar.tray"),
                    frame, frame, target.window, {"click"});
            else if (target.action == snowdesktop::StatusBarAction::ControlCenter)
                add(root + "/control-center", {}, "status-bar-control-center", "button",
                    _LW("statusBar.controlCenter"), frame, frame, target.window, {"click"}).nativeControlKey = "controlCenter";
            else if (target.action == snowdesktop::StatusBarAction::ShowDesktop)
                add(root + "/show-desktop", {}, "status-bar-show-desktop", "button",
                    target.tip, frame, frame, target.window, {"click"}).nativeControlKey = "showDesktop";
            else if (!target.metricKey.empty())
            {
                auto& metric = add(root + "/metric/" + target.metricKey, {}, "status-bar-metric", "button",
                    target.tip, frame, frame, target.window, {"hover", "click", "contextMenu", "drag", "drop"});
                metric.nativeControlKey = target.metricKey;
                metric.value = WideToUtf8(target.value);
            }
            else if (target.action == snowdesktop::StatusBarAction::InputMethod)
            {
                auto& mode = add(root + "/input-mode", {}, "status-bar-input-mode", "button",
                    target.tip, frame, frame, target.window, {"click"});
                mode.nativeControlKey = "inputMethod";
                mode.value = WideToUtf8(target.value);
            }
            else
                add(root + "/input-method", {}, "status-bar-input-method", "button",
                    target.tip, frame, frame, target.window, {"click"}).nativeControlKey = "inputMethodLayout";
        }
    if (systemPanel_)
    {
        if (const auto tray = systemPanel_->TrayWindow())
        {
            RECT panel{};
            if (GetWindowRect(tray, &panel))
            {
                OffsetRect(&panel, -virtualLeft_, -virtualTop_);
                add("tray-panel", {}, "tray-panel", "pane", _LW("statusBar.tray"), panel, panel, tray, {});
                size_t index = 0;
                for (auto frame : systemPanel_->TrayIconBounds())
                {
                    OffsetRect(&frame, -virtualLeft_, -virtualTop_);
                    add("tray-panel/icon/" + std::to_string(index++), "tray-panel", "tray-panel-icon",
                        "item", _LW("statusBar.tray"), frame, panel, tray, {"drag"});
                }
            }
        }
        const auto calendar = systemPanel_->CalendarWindow();
        for (const auto& row : systemPanel_->CalendarRows())
        {
            auto frame = row.screen;
            OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            std::vector<std::string> actions;
            if (row.clickable) actions.push_back("click");
            if (row.context) actions.push_back("contextMenu");
            auto& item = add("calendar/" + ElementKey(row.key), {}, "calendar-panel",
                row.context ? "item" : row.clickable ? "button" : "text",
                row.name, frame, frame, calendar, std::move(actions));
            item.nativeControlKey = row.key;
            item.selected = row.selected;
            item.enabled = row.enabled;
        }
        const auto window = systemPanel_->InputMethodWindow();
        for (const auto& row : systemPanel_->InputMethodRows())
        {
            auto frame = row.screen;
            OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            auto& item = add("input-method/" + ElementKey(row.key), {}, "input-method-panel", "item",
                row.name, frame, frame, window, {"click", "scroll"});
            item.nativeControlKey = row.key;
            item.value = WideToUtf8(row.language);
            item.selected = row.selected;
            item.enabled = row.enabled;
        }
    }
    if (IsLuaStackIndicatorVisible() && IsWindowVisible(floatingPopupHwnd_))
    {
        const auto& dots = luaStackIndicator_;
        const auto& stack = widgets_[FindWidgetIndexById(dots.stackId)];
        const bool horizontal = dots.dockAnchor && snowdesktop::DockStackIndicatorRunsHorizontally(dots.dockAnchor->edge);
        for (size_t i = 0; i < dots.visibleCount && dots.first + i < stack.childWidgetIds.size(); ++i)
        {
            const auto& id = stack.childWidgetIds[dots.first + i];
            const auto index = FindWidgetIndexById(id);
            if (index >= widgets_.size()) continue;
            RECT bounds = dots.bounds;
            const int offset = dots.padding + static_cast<int>(i) * dots.pitch;
            if (horizontal) { bounds.left += offset; bounds.right = bounds.left + dots.pitch; }
            else { bounds.top += offset; bounds.bottom = bounds.top + dots.pitch; }
            auto& button = add("stack-indicator/" + Key(dots.stackId) + "/" + Key(id), {},
                "stack-indicator", "button", widgets_[index].title, bounds, dots.bounds, floatingPopupHwnd_,
                {"hover", "click", "scroll"});
            button.widgetId = id;
            button.selected = stack.activeCategoryId == id;
        }
    }
    POINT pointer{}; snowdesktop::private_pointer::CursorPosition(&pointer); pointer.x -= virtualLeft_; pointer.y -= virtualTop_;
    for (const auto& host : persistentDockHosts_)
    {
        auto* dock = host->container;
        if (!dock || !IsWindowVisible(host->hwnd) || !IsDockContainerInteractionVisible(dock)) continue;
        MONITORINFOEXW monitor{}; monitor.cbSize = sizeof(monitor);
        if (!GetMonitorInfoW(host->monitor, &monitor)) continue;
        const auto root = "dock/" + Key(monitor.szDevice);
        const auto frame = dock->GetInteractiveBounds();
        add(root, {}, "dock", "toolbar", L"Dock", frame, frame, host->hwnd, {"hover", "scroll", "drop"});
        for (const auto& widget : dock->VisibleWidgetItems())
            barWidget(widget.id, host->hwnd, widget.bounds, root, true);
        for (const auto& entry : std::vector<std::pair<std::string, RECT>>{{"start", dock->GetWindowsButtonRect()}, {"search", dock->GetSearchRect()}})
            if (!IsRectEmpty(&entry.second))
                add(root + "/" + entry.first, root, "dock", "button", entry.first == "start" ? L"Start" : L"Search",
                    dock->GetElementVisualRect(entry.second, pointer),
                    entry.first == "start" ? frame : dock->GetSlotInteractionClip(frame, pointer, nullptr),
                    host->hwnd, {"click", "hover"});
        std::unordered_map<std::string, unsigned> occurrences;
        for (const auto& slot : dock->GetSlots())
        {
            auto* item = slot->GetItem(); if (!item) continue;
            const auto key = ItemKey(*item); const auto ordinal = occurrences[key]++;
            add(root + "/" + key + "/" + std::to_string(ordinal), root, "dock", "button", item->GetTitle(),
                dock->GetElementVisualRect(slot->GetBounds(), pointer),
                dock->GetSlotInteractionClip(frame, pointer, item), host->hwnd,
                {"click", "doubleClick", "contextMenu", "hover", "drag", "drop"});
        }
    }
    if (quickNavigation_->open && IsWindowVisible(quickNavigation_->hwnd))
    {
        const auto frame = quickNavigation_->rect;
        add("navigation", {}, "navigation", "pane", L"Quick Navigation", frame, frame, quickNavigation_->hwnd, {"hover", "scroll"});
        auto& edit = add("navigation/search", "navigation", "navigation", "edit", L"Search",
            GetQuickNavigationInputRect(frame), frame, quickNavigation_->hwnd, {"click", "hover", "setValue"});
        edit.backend = ElementBackend::NavigationSearch;
        edit.value = WideToUtf8(snowdesktop::text_input::DisplayText(quickNavigation_->searchEdit));
        for (int button = 0; button < 3; ++button)
            add("navigation/toolbar/" + std::to_string(button), "navigation", "navigation", "button",
                button == 0 ? L"Search scope" : button == 1 ? L"Settings" : L"Expand or collapse",
                GetQuickNavigationToolbarRect(frame, button), frame, quickNavigation_->hwnd, {"click", "hover"});
        if (UseQuickNavigationList())
        {
            const auto rows = BuildQuickNavigationListRows();
            std::unordered_map<std::string, unsigned> occurrences;
            for (size_t index = 0; index < rows.size(); ++index)
            {
                const auto& row = rows[index];
                const auto key = std::to_string(static_cast<int>(row.kind)) + "/" + Key(row.title) + "/" + Key(row.value);
                auto& element = add("navigation/row/" + key + "/" + std::to_string(occurrences[key]++), "navigation", "navigation", "item",
                    row.title, GetQuickNavigationListRowRect(index), GetQuickNavigationContentRect(frame), quickNavigation_->hwnd, {"click", "hover", "contextMenu"});
                element.enabled = row.enabled && row.kind != QuickNavigationListRow::Kind::Header && row.kind != QuickNavigationListRow::Kind::Notice;
            }
        }
        else
        {
            const auto entries = GetQuickNavigationEntries();
            std::unordered_map<std::string, unsigned> occurrences;
            for (const auto& region : quickNavigation_->hoverRegions)
            {
                const auto& target = region.target;
                auto key = std::to_string(static_cast<int>(target.kind)) + "/" + std::to_string(target.index);
                std::wstring name = L"Navigation control";
                if (target.kind == QuickNavigationPointerTargetKind::Item && target.index < entries.size())
                {
                    const auto& entry = entries[target.index]; name = entry.name;
                    if (entry.kind == QuickNavigationEntry::Kind::DesktopItem && entry.itemIndex < items_.size())
                        key = "item/desktop/" + Key(items_[entry.itemIndex].layoutKey);
                    else if (entry.widgetIndex < widgets_.size())
                        key = "item/widget/" + Key(widgets_[entry.widgetIndex].id) + "/" + Key(entry.path);
                    else key = "item/path/" + Key(entry.path);
                }
                // A result may have several painted hit regions. They share
                // its model identity but need distinct addressable references.
                add("navigation/control/" + key + "/" + std::to_string(occurrences[key]++), "navigation", "navigation", "button", name,
                    region.bounds, frame, quickNavigation_->hwnd, {"click", "hover", "contextMenu"});
            }
        }
    }
    if (luaFloatingWindows_)
    {
        result.coveredSurfaces.push_back("lua-floating");
        for (const auto& layer : luaFloatingWindows_->InputSurfaces())
        {
            auto frame = layer.bounds;
            OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            const auto surface = Utf8ToWide(layer.surface.substr(9));
            auto& element = add("lua-floating/" + Key(layer.id) + "/" + Key(surface), {},
                "lua-floating", "group", surface, frame, frame, layer.window, {"hover", "click", "contextMenu"});
            element.widgetId = layer.id;
            element.nativeControlKey = WideToUtf8(layer.id);
            if (layer.draggable) element.actions.push_back("drag");
        }
    }
    const bool native = !customDesktopVisible_ && nativeWidgets_;
    if (native)
    {
        result.coveredSurfaces.push_back("native-desktop-widget");
        for (const auto& owner : widgets_)
        {
            if (!owner.barPlacement.Native() && !owner.IsProjectedStorage()) continue;
            const auto content = FindWidgetIndexById(nativeWidgets_->PresentedContentId(owner.id));
            if (content >= widgets_.size() || SupportsStorageRenderer(widgets_[content].type)) continue;
            if (widgets_[content].collectionRenderer && windowsStorage)
            {
                const auto& storage = ResolveLuaWidgetFrameOwner(widgets_[content]);
                const auto* view = NativeStorageContainer(storage.id);
                if (view && view->UsesNativeDragPresentation()) continue;
            }
            const auto* active = &widgets_[content];
            const auto window = nativeWidgets_->WindowFor(owner.id);
            const auto bounds = nativeWidgets_->Bounds(owner.id);
            if (!window || !bounds || !IsWindowVisible(window)) continue;
            const std::string root = "native-desktop-widget/" + Key(owner.id);
            auto frame = *bounds;
            OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            auto& element = add(root, {}, "native-desktop-widget", "group", active->title, frame, frame, window,
                {"hover", "click", "doubleClick", "drag", "contextMenu", "scroll", "drop"});
            element.widgetId = active->id;
            element.nativeControlKey = WideToUtf8(active->id);
            if (snowdesktop::lua_stack::PositionLocked(widgets_, owner)) continue;
            DesktopWidget model;
            model.type = DesktopWidgetType::LuaScript;
            model.id = active->id;
            model.bounds = frame;
            model.showTitle = active->showTitle;
            model.cellScale = nativeWidgets_->ScaleFor(owner.id).value_or(1.f);
            const auto move = model.showTitle ? GetStandaloneWidgetMoveHandleRect(model) :
                GetStandaloneWidgetCompactMoveHandleRect(model);
            add(root + "/move", root, "native-desktop-widget", "button", active->title,
                move, frame, window, {"drag", "hover", "contextMenu"});
            add(root + "/resize", root, "native-desktop-widget", "separator", active->title,
                GetStandaloneWidgetResizeHandleRect(model), frame, window, {"drag", "hover"});
        }
    }
    if (IsLuaPanelHostedByFloatingWindow() && luaWidgetPanelAnimation_.IsInteractive() &&
        floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_))
    {
        const auto root = "lua-popup/" + Key(luaWidgetPanelRequest_.widgetId);
        const auto panel = GetLuaWidgetPanelRect();
        add(root, {}, "lua-popup", "pane", luaWidgetPanelRequest_.title, panel, panel,
            floatingPopupHwnd_, {"hover", "click", "scroll", "contextMenu"});
        const auto close = GetLuaWidgetPanelCloseRect();
        if (!IsRectEmpty(&close))
            add(root + "/close", root, "lua-popup", "button", luaWidgetPanelRequest_.title,
                close, panel, floatingPopupHwnd_, {"hover", "click"});
        result.coveredSurfaces.push_back("lua-popup");
    }
    if (widgetEngine_ && (native || (generalSettings_.softwareDesktopEnabled && customDesktopVisible_)))
    {
        using namespace snowdesktop::widget_runtime;
        for (const auto& widget : widgetEngine_->RuntimeAccessibilitySnapshots())
        {
            if (!widget.error.empty()) continue;
            const auto root = "lua/" + Key(widget.widgetId);
            const auto window = native ? nativeWidgets_->WindowFor(widget.widgetId) : hwnd_;
            if (!window) continue;
            RECT frame = widget.bounds;
            if (native)
            {
                auto bounds = nativeWidgets_->Bounds(widget.widgetId);
                if (!bounds) continue;
                frame = *bounds;
                OffsetRect(&frame, -virtualLeft_, -virtualTop_);
            }
            add(root, {}, "lua", "group", Utf8ToWide(widget.name), frame, frame, window, {"hover", "contextMenu"});
            const POINT origin{frame.left + virtualLeft_, frame.top + virtualTop_};
            for (const auto& node : widget.nodes)
            {
                Element element;
                element.id = root + "/" + ElementKey(node.semanticId);
                element.parent = node.parentIndex < widget.nodes.size() ? root + "/" + ElementKey(widget.nodes[node.parentIndex].semanticId) : root;
                element.surface = "lua"; element.role = node.role; element.name = node.name; element.value = node.valueText;
                element.bounds = ViewBounds(node.bounds, origin); element.clip = screen(frame);
                if (node.clip) { const auto clip = ViewBounds(*node.clip, origin); IntersectRect(&element.clip, &element.clip, &clip); }
                IntersectRect(&element.clip, &element.clip, &desktop);
                element.window = window; element.enabled = node.enabled && !node.busy; element.visible = !node.offscreen;
                element.focused = node.focused; element.checked = node.checked; element.expanded = node.expanded;
                element.password = node.password; element.backend = ElementBackend::Lua; element.widgetId = widget.widgetId; element.nodeKey = node.key;
                element.actions = {"hover"};
                const auto pattern = [&](ViewAccessibilityPattern value) { return HasViewAccessibilityPattern(node.patterns, value); };
                if (node.focusable) element.actions.push_back("focus");
                if (!node.key.empty())
                {
                    if (pattern(ViewAccessibilityPattern::Invoke)) element.actions.push_back("invoke");
                    if (pattern(ViewAccessibilityPattern::Toggle)) element.actions.push_back("toggle");
                    if (pattern(ViewAccessibilityPattern::SelectionItem)) element.actions.push_back("select");
                    if (pattern(ViewAccessibilityPattern::Value) && !node.valueReadOnly && !node.password) element.actions.push_back("setValue");
                    if (pattern(ViewAccessibilityPattern::RangeValue) && !node.rangeValueReadOnly) element.actions.push_back("setRangeValue");
                    if (pattern(ViewAccessibilityPattern::ExpandCollapse)) { element.actions.push_back("expand"); element.actions.push_back("collapse"); }
                    if (pattern(ViewAccessibilityPattern::Scroll)) element.actions.push_back("setScrollOffset");
                    if (element.actions.size() > 1) { element.actions.push_back("click"); element.actions.push_back("contextMenu"); }
                }
                result.elements.push_back(std::move(element));
            }
        }
    }
    for (const auto& control : snowdesktop::modern_menu::ActiveControls())
    {
        Element element;
        element.id = control.id; element.parent = control.parent; element.surface = "menu";
        element.role = control.pane ? "menu" : control.textInput ? "edit" : "menuitem";
        element.name = WideToUtf8(control.name); element.value = WideToUtf8(control.value);
        element.nativeControlKey = control.nativeControlKey;
        element.bounds = control.bounds; element.clip = control.clip; element.window = control.window;
        element.enabled = control.enabled; element.visible = IsWindowVisible(control.window) != FALSE;
        element.focused = control.focused; element.selected = control.selected;
        element.actions = control.pane ? std::vector<std::string>{"hover", "scroll"} : std::vector<std::string>{"hover", "click"};
        if (!control.pane) element.checked = control.checked;
        if (control.hasChildren) element.expanded = control.expanded;
        if (control.textInput)
        {
            element.backend = ElementBackend::MenuText; element.nodeKey = control.id;
            element.actions.push_back("setValue");
        }
        result.elements.push_back(std::move(element));
    }
    if (const HWND companion = snowdesktop::modern_menu::ActiveCompanionWindow())
    {
        RECT bounds{};
        if (GetWindowRect(companion, &bounds))
        {
            Element element;
            element.id = "component-preview/active";
            element.surface = "component-preview"; element.role = "pane";
            element.name = "Component preview"; element.bounds = element.clip = bounds;
            element.window = companion; element.visible = IsWindowVisible(companion) != FALSE;
            element.actions = {"hover", "click"};
            result.elements.push_back(std::move(element));
            result.coveredSurfaces.push_back("product-component-preview-window");
            result.pendingSurfaces.push_back("component-preview-button-catalog");
        }
    }
    if (renameInputWindow_ && IsWindowVisible(renameInputWindow_))
    {
        RECT bounds{};
        if (GetWindowRect(renameInputWindow_, &bounds) && !IsRectEmpty(&bounds))
        {
            Element element;
            element.id = "rename/editor"; element.surface = "rename"; element.role = "edit";
            element.name = WideToUtf8(_LW("app.menu.rename"));
            element.nativeControlKey = "rename";
            element.window = renameInputWindow_; element.bounds = element.clip = bounds;
            element.visible = true; element.enabled = IsWindowEnabled(renameInputWindow_) != FALSE;
            element.focused = snowdesktop::private_pointer::FocusWindow() == renameInputWindow_;
            element.actions = {"hover", "click"};
            const int length = GetWindowTextLengthW(renameInputWindow_);
            constexpr int limit = 4096;
            std::wstring text(static_cast<std::size_t>((std::min)(length, limit)) + 1, L'\0');
            const int copied = GetWindowTextW(renameInputWindow_, text.data(), static_cast<int>(text.size()));
            text.resize(static_cast<std::size_t>((std::max)(0, copied)));
            element.value = WideToUtf8(text);
            result.elements.push_back(std::move(element));
            result.coveredSurfaces.push_back("native-rename-editor");
            if (length > limit) result.pendingSurfaces.push_back("rename-editor-value-truncated");
        }
    }
    const auto settings = applicationControlRuntime_->settings.Elements(settingsWindow_ ? settingsWindow_->Window() : nullptr);
    if (!settings.empty())
    {
        result.coveredSurfaces.push_back("settings-uia-cached");
        result.elements.insert(result.elements.end(), settings.begin(), settings.end());
    }
    else result.pendingSurfaces.push_back("settings-window-needs-refresh");
    if (applicationControlRuntime_->settings.Current().truncated)
        result.pendingSurfaces.push_back("settings-traversal-truncated");
    // The unreleased semantic action dispatcher has been removed. Catalogs
    // describe pointer affordances; clients dispatch real coordinate events.
    for (auto& element : result.elements)
        std::erase_if(element.actions, [](const auto& action) {
            return action != "hover" && action != "click" && action != "doubleClick" &&
                action != "contextMenu" && action != "drag" && action != "drop" && action != "scroll";
        });
    result.Finish(); return result;
}
