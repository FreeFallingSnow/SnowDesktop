#include "app/app.h"
#include "app/dock/desktop_content_migration_mask.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "common/utils.h"
#include "settings/settings_window.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"
#include "app_control_runtime.h"
#include "platform/control/control_elements.h"
#include "system/panel/system_panel.h"
#include "system/status_bar/status_bar.h"
#include "layout/widget_displacement.h"
#include "platform/control/control_protocol.h"
#include "data/data_paths.h"
#include "ui/menu/modern_menu.h"
#include "ui/render/choice_dialog.h"
#include "demo/builtin_scenes.h"
#include "desktop/desktop_source.h"
#include "widget/runtime/widget_engine.h"
#include <algorithm>

namespace
{
using namespace snowdesktop::control;
Value Rect(const RECT& rect)
{
    return Object({{"left", Number(rect.left)}, {"top", Number(rect.top)},
        {"right", Number(rect.right)}, {"bottom", Number(rect.bottom)}});
}
Value CaptureValue(const snowdesktop::screen_capture::State& state)
{
    return Object({{"id", String(state.id)}, {"status", String(state.status)}, {"error", String(state.error)},
        {"path", String(WideToUtf8(state.path.wstring()))}, {"monitorId", String(WideToUtf8(state.monitor.id))},
        {"kind", String(state.kind)}, {"source", String(state.source)},
        {"directory", String(WideToUtf8(state.directory.wstring()))},
        {"manifestPath", String(WideToUtf8(state.manifestPath.wstring()))},
        {"frameMapPath", String(WideToUtf8(state.frameMapPath.wstring()))},
        {"fps", Number(state.fps)}, {"durationMs", Number(state.durationMs)},
        {"frames", String(std::to_string(state.frames))}, {"capturedFrames", String(std::to_string(state.capturedFrames))},
        {"duplicatedFrames", String(std::to_string(state.duplicatedFrames))},
        {"discardedFrames", String(std::to_string(state.discardedFrames))},
        {"firstFrameTime100ns", String(std::to_string(state.firstFrameTime100ns))},
        {"lastFrameTime100ns", String(std::to_string(state.lastFrameTime100ns))},
        {"captureStartedUnixMs", Number(static_cast<double>(state.captureStartedUnixMs))},
        {"elapsed100ns", String(std::to_string(state.elapsed100ns))},
        {"encodedDuration100ns", String(std::to_string(state.encodedDuration100ns))},
        {"monitorBounds", Rect(state.monitor.bounds)}, {"width", Number(state.width)}, {"height", Number(state.height)},
        {"includeSystemCursor", Boolean(state.systemCursor)}, {"colorSpace", String("sdr-bgra8")},
        {"startedUnixMs", Number(static_cast<double>(state.startedUnixMs))},
        {"finishedUnixMs", Number(static_cast<double>(state.finishedUnixMs))},
        {"frameTime100ns", String(std::to_string(state.frameTime100ns))}, {"processId", Number(GetCurrentProcessId())}});
}
Value SettingsAutomationValue(const snowdesktop::settings_automation::State& state)
{
    return Object({{"id", String(state.id)}, {"status", String(state.status)}, {"kind", String(state.kind)},
        {"error", String(state.error)}, {"elementId", String(state.elementId)}, {"action", String(state.action)},
        {"elementCount", Number(static_cast<double>(state.elementCount))}, {"truncated", Boolean(state.truncated)},
        {"startedUnixMs", Number(static_cast<double>(state.startedUnixMs))},
        {"finishedUnixMs", Number(static_cast<double>(state.finishedUnixMs))}});
}
Value DemoValue(const snowdesktop::demo::ExportState& state)
{
    return Object({{"id", String(state.id)}, {"status", String(state.status)}, {"error", String(state.error)},
        {"directory", String(WideToUtf8(state.directory.wstring()))}, {"frames", Number(state.frames)},
        {"completedFrames", Number(state.completedFrames)}, {"sourceExeSha256", String(state.sourceExeSha256)},
        {"startedUnixMs", Number(static_cast<double>(state.startedUnixMs))},
        {"finishedUnixMs", Number(static_cast<double>(state.finishedUnixMs))}, {"manifest", state.manifest}});
}
Value WidgetValue(const DesktopWidget& widget, bool grouped, RECT bounds)
{
    const char* type = "unknown";
    switch (widget.type)
    {
    case DesktopWidgetType::Collection: type = "collection"; break;
    case DesktopWidgetType::CollectionGroup: type = "collection-group"; break;
    case DesktopWidgetType::FileCategories: type = "file-categories"; break;
    case DesktopWidgetType::FolderMapping: type = "folder-mapping"; break;
    case DesktopWidgetType::FileGroup: type = "file-group"; break;
    case DesktopWidgetType::LuaScript: type = "lua"; break;
    case DesktopWidgetType::LuaStack: type = "luaStack"; break;
    }
    Value members = Array();
    for (const auto& id : widget.childWidgetIds) members.array.push_back(String(WideToUtf8(id)));
    return Object({{"id", String(WideToUtf8(widget.id))}, {"type", String(type)},
        {"title", String(WideToUtf8(widget.title))}, {"pageId", String(WideToUtf8(widget.gridCell.pageId))},
        {"column", Number(widget.gridCell.column)}, {"row", Number(widget.gridCell.row)},
        {"columns", Number(widget.gridSpan.columns)}, {"rows", Number(widget.gridSpan.rows)},
        {"grouped", Boolean(grouped)}, {"bounds", Rect(bounds)},
        {"activeMemberId", String(widget.type == DesktopWidgetType::LuaStack ? WideToUtf8(widget.activeCategoryId) : "")},
        {"memberCount", Number(static_cast<double>(widget.childWidgetIds.size()))}, {"memberIds", std::move(members)}});
}
std::string Revision(const Value& value)
{
    // A content identity, not a monotonic counter. Includes native items so
    // manual file rearrangement also invalidates a pending placement request.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : Serialize(value)) { hash ^= byte; hash *= 1099511628211ULL; }
    return std::to_string(hash);
}
}

void DesktopApp::InitializeApplicationControl()
{
    applicationControlRuntime_ = std::make_unique<snowdesktop::app_control::Runtime>();
    if (!applicationControl_.Start([this](std::string_view method, const snowdesktop::control::Value& params) {
        return HandleApplicationControl(method, params);
    }, {}, 5000, [this] { return generalSettings_.agentOperationsEnabled; }))
    {
        const auto message = L"Application control IPC unavailable, error=" + std::to_wstring(applicationControl_.LastError());
        WriteDiagnosticLogEntry(message.c_str());
    }
}

snowdesktop::control::Value DesktopApp::ApplicationControlLayout(bool includeDesktopItems) const
{
    using namespace snowdesktop::control;
    Value pages = Array(), widgets = Array(), items = Array();
    for (const auto& page : gridPages_)
        pages.array.push_back(Object({{"id", String(WideToUtf8(page.id))},
            {"monitorId", String(WideToUtf8(page.monitorId))}, {"bounds", Rect(page.bounds)},
            {"columns", Number(page.columns)}, {"rows", Number(page.rows)},
            {"dpiX", Number(page.dpiX)}, {"dpiY", Number(page.dpiY)}}));
    std::unordered_map<std::wstring, std::string> owners;
    for (const auto& widget : widgets_)
    {
        auto value = WidgetValue(widget, IsGroupedWidget(widget),
            widget.barPlacement.Native() ? GetStandaloneWidgetFrameRect(widget) : widget.bounds);
        if (includeDesktopItems && IsGroupWidgetType(widget.type))
            value.object.at("activeMemberId") = String(WideToUtf8(widget.activeCategoryId));
        if (includeDesktopItems && widget.type == DesktopWidgetType::FolderMapping)
        {
            value.object.emplace("folderPath", String(WideToUtf8(widget.sourceFolderPath)));
            if (!widget.sourceDesktopItemKey.empty())
                value.object.emplace("folderItemId", String(WideToUtf8(widget.sourceDesktopItemKey)));
        }
        else if (includeDesktopItems)
        {
            auto members = Array();
            for (const auto& key : widget.itemKeys)
            {
                members.array.push_back(String(WideToUtf8(key)));
                owners.try_emplace(ToUpperInvariant(key), WideToUtf8(widget.id));
            }
            value.object.emplace("itemIds", std::move(members));
            value.object.emplace("scrollContainer", Boolean(widget.scrollContainerMode));
        }
        widgets.array.push_back(std::move(value));
    }
    for (const auto& item : items_)
    {
        auto value = Object({{"key", String(WideToUtf8(item.layoutKey))},
            {"pageId", String(WideToUtf8(item.gridCell.pageId))}, {"column", Number(item.gridCell.column)},
            {"row", Number(item.gridCell.row)}, {"columns", Number(item.gridSpan.columns)}, {"rows", Number(item.gridSpan.rows)}});
        if (includeDesktopItems)
        {
            const auto owner = owners.find(ToUpperInvariant(item.layoutKey));
            value.object.emplace("name", String(WideToUtf8(item.name)));
            value.object.emplace("ownerWidgetId", String(owner == owners.end() ? "" : owner->second));
            value.object.emplace("onDesktop", Boolean(!IsItemInAnyWidget(item) && item.gridCell.pageId != kDockPageId));
        }
        items.array.push_back(std::move(value));
    }
    if (!includeDesktopItems)
    {
        const auto identity = Object({{"pages", pages}, {"widgets", widgets}, {"items", std::move(items)}});
        return Object({{"layoutRevision", String(Revision(identity))}, {"pages", std::move(pages)}, {"widgets", std::move(widgets)}});
    }
    auto state = Object({{"pages", std::move(pages)}, {"widgets", std::move(widgets)}, {"items", std::move(items)}});
    auto dockOnly = Array();
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem && !entry.keepOnDesktop)
            dockOnly.array.push_back(String(WideToUtf8(entry.reference)));
    auto mapped = Array();
    for (const auto& widget : widgets_)
        if (widget.type == DesktopWidgetType::FolderMapping)
            mapped.array.push_back(Object({{"id", String(WideToUtf8(widget.id))},
                {"path", String(WideToUtf8(widget.sourceFolderPath))}, {"itemId", String(WideToUtf8(widget.sourceDesktopItemKey))}}));
    state.object.emplace("layoutRevision", String(Revision(Object({
        {"layout", state}, {"dockOnly", std::move(dockOnly)}, {"mappedSources", std::move(mapped)},
        {"geometryRevision", String(std::to_string(layoutPassRevision_))}}))));
    return state;
}

snowdesktop::control::Value DesktopApp::HandleApplicationControl(
    std::string_view method, const snowdesktop::control::Value& params)
{
    using namespace snowdesktop::control;
    if (!startupInitializationComplete_ || exitRequested_)
        throw Error("not_ready", "Application is starting or shutting down");
    if (method == "ui.openTrayMenu" || method == "ui.dismissChoiceDialog" || method == "ui.selectDesktopStyleScope" ||
        method == "ui.openCalendar" || method == "ui.dismissCalendar" ||
        method == "input.begin" || method == "input.pointer" || method == "input.keyboard" || method == "input.state" || method == "input.end")
        return HandlePrivatePointer(method, params);
    if (method == "settings.search" || method == "settings.catalog" || method == "settings.get" ||
        method == "settings.update" || method == "settings.reset" || method == "settings.action")
        return HandleControlSettings(method, params);
    if (method == "desktop.inspect" || method == "desktop.previewEdits" || method == "desktop.applyEdits")
        return HandleControlDesktopEdits(method, params);
    if (method == "preview.describe") { Fields(params, {}); return snowdesktop::demo::Describe(); }
    if (method == "preview.render")
    {
        Fields(params, {"scene"}); const auto* value = params.Find("scene");
        if (!value) throw Error("invalid_params", "scene is required", -32602);
        const auto scene = snowdesktop::demo::ParseScene(*value);
        wchar_t executable[32768]{};
        const auto length = GetModuleFileNameW(nullptr, executable, 32768);
        if (!length || length >= 32768) throw Error("demo_host_unavailable", "Cannot identify the current render host");
        std::string error;
        if (!applicationControlRuntime_->demo.Start(scene, executable,
            std::filesystem::path(GetDataDirectoryPath()) / L"Automation" / L"Demos", error))
            throw Error(error, "Scene export could not start");
        ScheduleDataCleanup();
        return DemoValue(applicationControlRuntime_->demo.Current());
    }
    if (method == "preview.state" || method == "preview.cancel")
    {
        Fields(params, {"id"}); const auto state = applicationControlRuntime_->demo.Current();
        if (Text(params, "id") != state.id) throw Error("demo_not_found", "This export is no longer the current task");
        if (method == "preview.cancel" && state.status == "running") applicationControlRuntime_->demo.Cancel();
        return DemoValue(applicationControlRuntime_->demo.Current());
    }
    if (method == "ui.settingsRefresh")
    {
        Fields(params, {}); std::string error;
        if (!applicationControlRuntime_->settings.Refresh(settingsWindow_ ? settingsWindow_->Window() : nullptr, error))
            throw Error(error, "Settings tree refresh could not start");
        return SettingsAutomationValue(applicationControlRuntime_->settings.Current());
    }
    if (method == "ui.settingsState")
    {
        Fields(params, {"id"}); const auto state = applicationControlRuntime_->settings.Current();
        if (Text(params, "id") != state.id) throw Error("settings_task_not_found", "This settings task is no longer current");
        return SettingsAutomationValue(state);
    }
    if (method == "capture.monitors")
    {
        Fields(params, {}); auto monitors = Array();
        for (const auto& monitor : snowdesktop::screen_capture::Monitors())
            monitors.array.push_back(Object({{"id", String(WideToUtf8(monitor.id))},
                {"bounds", Rect(monitor.bounds)}, {"primary", Boolean(monitor.primary)}}));
        return Object({{"coordinateSpace", String("physical-screen-pixels")}, {"monitors", std::move(monitors)}});
    }
    if (method == "capture.screenshot")
    {
        Fields(params, {"monitorId", "includeSystemCursor"});
        auto monitor = Text(params, "monitorId", false); if (monitor.empty()) monitor = "primary";
        const auto* cursor = params.Find("includeSystemCursor");
        if (cursor && !cursor->IsBoolean()) throw Error("invalid_params", "includeSystemCursor must be boolean", -32602);
        std::string error;
        if (!applicationControlRuntime_->capture.Screenshot(Utf8ToWide(monitor),
            std::filesystem::path(GetDataDirectoryPath()) / L"Automation" / L"Captures", cursor && cursor->boolean, error))
            throw Error(error.empty() ? "capture_unavailable" : error, "Screenshot request could not start");
        ScheduleDataCleanup();
        return CaptureValue(applicationControlRuntime_->capture.Current());
    }
    if (method == "capture.record")
    {
        Fields(params, {"monitorId", "includeSystemCursor", "durationMs", "fps"});
        auto monitor = Text(params, "monitorId", false); if (monitor.empty()) monitor = "primary";
        const auto* cursor = params.Find("includeSystemCursor");
        if (cursor && !cursor->IsBoolean()) throw Error("invalid_params", "includeSystemCursor must be boolean", -32602);
        const unsigned duration = static_cast<unsigned>(Integer(params, "durationMs", 100, 120000));
        const unsigned fps = static_cast<unsigned>(Integer(params, "fps", 1, 60));
        std::string error;
        if (!applicationControlRuntime_->capture.Record(Utf8ToWide(monitor),
            std::filesystem::path(GetDataDirectoryPath()) / L"Automation" / L"Captures", cursor && cursor->boolean,
            duration, fps, error)) throw Error(error.empty() ? "capture_unavailable" : error, "Recording request could not start");
        ScheduleDataCleanup();
        return CaptureValue(applicationControlRuntime_->capture.Current());
    }
    if (method == "capture.state" || method == "capture.cancel")
    {
        Fields(params, {"id"}); const auto state = applicationControlRuntime_->capture.Current();
        if (Text(params, "id") != state.id) throw Error("capture_not_found", "This capture is no longer the current task");
        if (method == "capture.cancel" && state.status == "running") applicationControlRuntime_->capture.Cancel();
        return CaptureValue(applicationControlRuntime_->capture.Current());
    }
    if (method == "ui.snapshot")
    {
        Fields(params, {});
        auto result = ApplicationControlElements().ToJson();
        if (const auto dialog = snowdesktop::choice_dialog::Inspect())
        {
            auto choice = Object({
                {"id", String(dialog->id)}, {"title", String(WideToUtf8(dialog->title))},
                {"bounds", Rect(dialog->bounds)}, {"canDismiss", Boolean(dialog->canDismiss)},
                {"repeatCount", Number(dialog->repeatCount)},
                {"theme", String(dialog->highContrast ? "high-contrast" : dialog->light ? "light" : "dark")}});
            if (!dialog->layout.empty())
                choice.object.emplace("desktopStyleScope", Object({
                    {"content", String(WideToUtf8(dialog->layout))},
                    {"here", String(WideToUtf8(dialog->applyHere))},
                    {"all", String(WideToUtf8(dialog->applyAll))}}));
            result.object.emplace("choiceDialog", std::move(choice));
        }
        if (systemPanel_)
        {
            if (const auto scene = systemPanel_->InputMethodScene())
                result.object.emplace("inputMethodPresentation", Object({
                    {"opening", Boolean(scene->opening)}, {"firstKey", String(scene->firstKey)},
                    {"firstName", String(WideToUtf8(scene->firstName))}, {"selectedKey", String(scene->selectedKey)},
                    {"selectedName", String(WideToUtf8(scene->selectedName))}, {"hoveredKey", String(scene->hoveredKey)},
                    {"selectionChanges", Number(scene->selectionChanges)}}));
        }
        return result;
    }
    if (method == "ui.dismissMenu")
    {
        Fields(params, {});
        if (applicationControlRuntime_->privatePointer.Current().pendingEvents)
            throw Error("busy", "Wait for private pointer events before dismissing its menu");
        snowdesktop::modern_menu::DismissActive();
        return Object({{"status", String("accepted")}});
    }
    if (method == "app.getState")
    {
        Fields(params, {});
        const auto* popup = GetOpenPopupWidget();
        const auto popupId = dockFolderPopupOpen_ && !dockFolderPopupMappingWidgetId_.empty()
            ? WideToUtf8(dockFolderPopupMappingWidgetId_) : (popup ? WideToUtf8(popup->id) : "");
        const auto snapshot = settingsController_ ? settingsController_->Snapshot() : nullptr;
        const HWND settings = settingsWindow_ ? settingsWindow_->Window() : nullptr;
        const bool settingsVisible = settings && IsWindowVisible(settings);
        const HWND navigation = quickNavigation_->hwnd;
        RECT navigationFrame{};
        const bool hasFrame = navigation && IsWindowVisible(navigation) &&
            GetWindowRect(navigation, &navigationFrame);
        const auto migration = snapshot ? snapshot->desktopContentMigration : snowdesktop::DesktopContentMigrationStatus{};
        auto bars = Array();
        if (statusBar_)
            for (const auto& bar : statusBar_->InspectPresentation())
                bars.array.push_back(Object({
                    {"monitorId", String(WideToUtf8(bar.monitorId))}, {"merged", Boolean(bar.merged)},
                    {"registered", Boolean(bar.registered)}, {"visible", Boolean(bar.visible)},
                    {"topmost", Boolean(bar.topmost)}, {"desktopLayer", Boolean(bar.desktopLayer)},
                    {"showOnlyWhenSummoned", Boolean(bar.showOnlyWhenSummoned)},
                    {"maximizedAppOverlap", Boolean(bar.maximizedAppOverlap)}, {"revealed", Boolean(bar.revealed)},
                    {"panelOpen", Boolean(systemPanel_ && systemPanel_->IsOpenForMonitor(bar.monitor))}}));
        return Object({{"processId", Number(GetCurrentProcessId())},
            {"statusBars", std::move(bars)},
            {"runtimeMode", String("complete-desktop-host")},
            {"dataDirectory", String(WideToUtf8(GetDataDirectoryPath()))},
            {"desktopDirectory", String(WideToUtf8(snowdesktop::desktop_source::Directory()))},
            {"debugProfile", Boolean(snowdesktop::debug_profile::Enabled())},
            {"demoModeEnabled", Boolean(generalSettings_.demoModeEnabled)},
            {"locale", String(Locale::Instance().GetEffectiveLanguage())},
            {"desktopEnabled", Boolean(generalSettings_.softwareDesktopEnabled)},
            {"desktopVisible", Boolean(customDesktopVisible_)},
            {"presentationReady", Boolean(!desktopStartupPresentationPending_)},
            {"settingsWindow", Object({
                {"pending", Boolean(settingsWindowOpening_ || settingsWindowOpenRequest_.Pending())},
                {"visible", Boolean(settingsVisible)},
                {"minimized", Boolean(settings && IsIconic(settings))},
                {"foreground", Boolean(settings && IsSettingsApplicationWindow(GetForegroundWindow()))},
                {"page", String(settingsVisible && snapshot && snapshot->sessionActive
                    ? std::string(SettingsPageKey(snapshot->route.page)) : std::string{})}})},
            {"dragPreviewVisible", Boolean(dragPreviewHwnd_ && IsWindowVisible(dragPreviewHwnd_))},
            {"desktopContentMigration", Object({{"running", Boolean(migration.running)},
                {"visibleMasks", Number(snowdesktop::DesktopContentMigrationMask::VisibleCount())},
                {"storing", Boolean(migration.storing)}, {"completed", Number(migration.completed)},
                {"total", Number(migration.total)}, {"locationLocked", Boolean(migration.locationLocked)}})},
            {"navigationOpen", Boolean(quickNavigation_->open)},
            {"navigationWindow", hasFrame ? Object({
                {"bounds", Rect(navigationFrame)},
                {"foreground", Boolean(GetForegroundWindow() == navigation)},
                {"resizing", Boolean(quickNavigation_->animation.Resize().IsAnimating())}
            }) : Value{}},
            {"menuOpen", Boolean(snowdesktop::modern_menu::IsActive())},
            {"floatingDockVisible", Boolean(floatingDockVisible_)},
            {"popupWidgetId", String(popupId)},
            {"popupAnimating", Boolean(popupAnimation_.IsAnimating())},
            {"navigationAnimating", Boolean(quickNavigation_->animation.IsAnimating())},
            {"layoutRevision", ApplicationControlLayout().object.at("layoutRevision")}});
    }
    if (method == "desktop.getLayout" || method == "widgets.list")
    {
        Fields(params, {});
        return ApplicationControlLayout();
    }
    const auto widgetIndex = [&] {
        const auto index = FindWidgetIndexById(Utf8ToWide(Text(params, "id")));
        if (index >= widgets_.size()) throw Error("not_found", "Widget does not exist");
        return index;
    };
    if (method == "widgets.get")
    {
        Fields(params, {"id"});
        const auto index = widgetIndex();
        return Object({{"widget", WidgetValue(widgets_[index], IsGroupedWidget(widgets_[index]),
            widgets_[index].barPlacement.Native() ? GetStandaloneWidgetFrameRect(widgets_[index]) : widgets_[index].bounds)},
            {"layoutRevision", ApplicationControlLayout().object.at("layoutRevision")}});
    }
    if (method == "widgets.agentActions")
    {
        Fields(params, {"id"});
        const auto index = widgetIndex();
        const auto& widget = widgets_[index];
        if (widget.type != DesktopWidgetType::LuaScript || !widgetEngine_)
            throw Error("widget_actions_unavailable", "The target must be a loaded Lua component");
        const auto definitions = widgetEngine_->ReadWidgetAgentActions(widget.id);
        if (!definitions)
            throw Error("widget_actions_unavailable", "The component is not loaded or its action declaration is invalid");
        auto actions = Object();
        for (const auto& [id, definition] : *definitions)
        {
            auto arguments = Object();
            for (const auto& [name, argument] : definition.arguments)
                arguments.object.emplace(name, Object({{"type", String(argument.type)},
                    {"description", String(argument.description)}, {"required", Boolean(argument.required)}}));
            actions.object.emplace(id, Object({{"description", String(definition.description)},
                {"arguments", std::move(arguments)}}));
        }
        return Object({{"id", String(Text(params, "id"))}, {"actions", std::move(actions)}});
    }
    // Do not enter UI actions from a nested modal loop or interrupt a live drag.
    if (applicationControlRuntime_->privatePointer.Current().enabled || mouseDown_ || dragSession_.IsActive() || widgetAction_ != WidgetAction::None || HasActiveContextMenuSession())
        throw Error("busy", "A pointer operation or context menu is active");
    if (desktopStartupPresentationPending_)
        throw Error("not_ready", "The first desktop frame is not ready");
    if (method == "widgets.invokeAgentAction")
    {
        Fields(params, {"id", "action", "arguments"});
        const auto index = widgetIndex();
        const auto widgetId = widgets_[index].id;
        if (widgets_[index].type != DesktopWidgetType::LuaScript || !widgetEngine_)
            throw Error("widget_actions_unavailable", "The target must be a loaded Lua component");
        const auto definitions = widgetEngine_->ReadWidgetAgentActions(widgetId);
        if (!definitions)
            throw Error("widget_actions_unavailable", "The component is not loaded or its action declaration is invalid");
        const auto action = Text(params, "action");
        const auto definition = definitions->find(action);
        if (definition == definitions->end())
            throw Error("widget_action_not_found", "The component did not declare this agent action");
        const auto empty = Object();
        const auto* supplied = params.Find("arguments");
        const auto& arguments = supplied ? *supplied : empty;
        if (!snowdesktop::widget_runtime::ValidateAgentArguments(definition->second, arguments))
            throw Error("invalid_params", "Arguments must match the declared widget agent action", -32602);
        if (!widgetEngine_->InvokeWidgetAgentAction(widgetId, action, arguments))
            throw Error("widget_action_failed", "The component did not successfully handle the agent action");
        return Object({{"id", String(Text(params, "id"))}, {"action", String(action)},
            {"status", String("delivered")}});
    }
    if (method == "widgets.place")
    {
        Fields(params, {"id", "pageId", "column", "row", "columns", "rows", "ifLayoutRevision"});
        if (!generalSettings_.softwareDesktopEnabled) throw Error("disabled", "Software desktop is disabled");
        if (GetOpenPopupWidget() || quickNavigation_->open)
            throw Error("busy", "Close popups and Quick Navigation before changing the layout");
        if (Text(params, "ifLayoutRevision") != ApplicationControlLayout().object.at("layoutRevision").string)
            throw Error("stale_layout", "Query the current layout before applying this placement");
        const auto index = widgetIndex();
        if (IsGroupedWidget(widgets_[index])) throw Error("invalid_target", "Move the parent group instead");
        if (widgets_[index].barPlacement.ReplacesDesktop())
            throw Error("invalid_target", "This component does not have a desktop placement");
        GridCell cell{Utf8ToWide(Text(params, "pageId")), Integer(params, "column", 0, 65535), Integer(params, "row", 0, 65535)};
        GridSpan span{Integer(params, "columns", 1, 65535), Integer(params, "rows", 1, 65535)};
        const auto* page = snowdesktop::widget_displacement::FindPage(gridPages_, cell.pageId);
        if (!page || cell.column >= page->columns || cell.row >= page->rows ||
            span.columns > page->columns - cell.column || span.rows > page->rows - cell.row)
            throw Error("invalid_placement", "Placement must fit an existing page");
        const auto clamped = snowdesktop::widget_displacement::ClampSpan(widgets_[index], span,
            page->columns - cell.column, page->rows - cell.row);
        if (clamped.columns != span.columns || clamped.rows != span.rows)
            throw Error("invalid_placement", "Widget does not support the requested span");
        const bool moving = widgets_[index].gridSpan.columns == span.columns && widgets_[index].gridSpan.rows == span.rows;
        PlaceWidgetWithDisplacement(index, cell, span, moving);
        const auto& placed = widgets_[index];
        if (placed.gridCell.pageId != cell.pageId || placed.gridCell.column != cell.column || placed.gridCell.row != cell.row ||
            placed.gridSpan.columns != span.columns || placed.gridSpan.rows != span.rows)
            throw Error("placement_rejected", "Existing layout rules rejected the placement");
        InvalidateDragStaticScene();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return Object({{"status", String("applied")}, {"persistence", String("queued")}, {"layout", ApplicationControlLayout()}});
    }
    if (method == "widgets.open")
    {
        Fields(params, {"id"});
        const bool native = NativeStorageActive();
        if (!native && (!generalSettings_.softwareDesktopEnabled || !customDesktopVisible_))
            throw Error("disabled", "Desktop is not visible");
        const auto index = widgetIndex();
        const auto& widget = widgets_[index];
        if (!SupportsStorageRenderer(widget.type) || (native && (!widget.IsProjectedStorage() || IsRectEmpty(&widget.bounds))) ||
            (IsGroupedWidget(widget) && !IsPresentedStackStorage(widget)))
            throw Error("invalid_target", "Use a visible native storage widget");
        if (popupAnimation_.IsAnimating()) throw Error("busy", "Popup animation is active");
        const auto* current = GetOpenPopupWidget();
        const auto currentId = dockFolderPopupOpen_ && !dockFolderPopupMappingWidgetId_.empty()
            ? dockFolderPopupMappingWidgetId_ : (current ? current->id : std::wstring{});
        if (!current || currentId != widget.id)
        {
            if (current) throw Error("busy", "Close the current popup before opening another");
            OpenCollectionPopupAt(index, {widget.bounds.left + (widget.bounds.right - widget.bounds.left) / 2,
                widget.bounds.top + (widget.bounds.bottom - widget.bounds.top) / 2});
        }
        return Object({{"status", String("accepted")}});
    }
    if (method == "widgets.close") { Fields(params, {}); if (GetOpenPopupWidget()) CloseCollectionPopup(); }
    else if (method == "navigation.open")
    {
        Fields(params, {});
        if (!quickNavigation_->open) OpenQuickNavigation();
        if (!quickNavigation_->open) throw Error("unavailable", "Quick Navigation could not be opened");
    }
    else if (method == "navigation.close") { Fields(params, {}); if (quickNavigation_->open) CloseQuickNavigation(); }
    else if (method == "dock.show")
    {
        Fields(params, {});
        if (!generalSettings_.dockEnabled) throw Error("disabled", "Dock is disabled");
        if (ExplorerRecoveryActive()) throw Error("busy", "Explorer recovery is in progress");
        ShowFloatingDock();
    }
    else if (method == "dock.hide") { Fields(params, {}); CloseAllFloatingDocks(); }
    else if (method == "settings.open")
    {
        Fields(params, {"page", "widgetId", "activate"});
        const auto* activation = params.Find("activate");
        if (activation && !activation->IsBoolean())
            throw Error("invalid_params", "activate must be boolean", -32602);
        const bool activate = activation && activation->boolean;
        const auto widgetId = Text(params, "widgetId", false);
        if (!widgetId.empty())
        {
            if (params.Find("page")) throw Error("invalid_params", "Use either page or widgetId", -32602);
            const auto id = Utf8ToWide(widgetId);
            if (FindWidgetIndexById(id) >= widgets_.size())
            {
                if (!settingsWindow_ || !id.starts_with(L"mod-"))
                    throw Error("not_found", "Widget does not exist");
                const auto& pages = settingsWindow_->HostOptions().modPages;
                if (!pages || !std::ranges::any_of(pages(), [&](const auto& page) { return page.id == id; }))
                    throw Error("not_found", "Shared widget settings page is unavailable");
            }
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForWidget(id), activate);
        }
        else
        {
            using Page = snowdesktop::SettingsPage;
            constexpr Page pages[]{Page::General, Page::Desktop, Page::Widgets, Page::BackupAndData, Page::About,
                Page::Dock, Page::Taskbar, Page::QuickNavigation, Page::ThemeManager, Page::StatusBar,
                Page::AppearanceTheme, Page::AppearanceWidgets, Page::AppearanceDesktopIcons, Page::AppearanceIconBeautification,
                Page::WidgetBehavior, Page::AnimationPerformance, Page::ScreenTime};
            const auto key = Text(params, "page", false);
            Page selected = Page::General;
            bool found = key.empty();
            for (const auto page : pages) if (SettingsPageKey(page) == key) { selected = page; found = true; }
            if (!found) throw Error("invalid_params", "Unsupported settings page", -32602);
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(selected), activate);
        }
    }
    else throw Error("method_not_found", "Unknown method", -32601);
    return Object({{"status", String("accepted")}});
}
