#include "settings_route.h"

#include <utility>

namespace snowdesktop
{
namespace
{

bool IsCustomThemeFocus(std::string_view focusId) noexcept
{
    return focusId == "personalization.backgroundColor" ||
        focusId == "personalization.borderColor" ||
        focusId == "personalization.widgetAlpha" ||
        focusId == "personalization.backgroundOpacity" ||
        focusId == "personalization.borderAlpha" ||
        focusId == "personalization.borderOpacity" ||
        focusId == "personalization.borderWidth" ||
        focusId == "personalization.edgeHighlight" ||
        focusId == "personalization.edgeHighlightWidth" ||
        focusId == "personalization.edgeHighlightStrength" ||
        focusId == "personalization.enableGradient" ||
        focusId == "personalization.gradientEndAlpha" ||
        focusId == "personalization.glass" ||
        focusId == "personalization.acrylic" ||
        focusId == "personalization.blurRadius" ||
        focusId == "personalization.contentTheme";
}

bool IsWidgetLayoutFocus(std::string_view focusId) noexcept
{
    return focusId == "personalization.cornerRadius" ||
        focusId == "personalization.barHeight" ||
        focusId == "personalization.widgetTransformCursors";
}

bool IsWidgetBehaviorFocus(std::string_view focusId) noexcept
{
    return focusId == "personalization.scrollableTitleBarOnTop" ||
        focusId == "personalization.folderDoubleClickPreview" ||
        focusId == "personalization.popupHoverOpen" ||
        focusId == "personalization.groupTabHoverSwitch" ||
        focusId == "personalization.categoryTabHoverSwitch" ||
        focusId == "personalization.tabHoverDelayMs" ||
        focusId == "personalization.popupHoverDelayMs" ||
        focusId == "personalization.popupCloseOnMouseLeave" ||
        focusId == "personalization.showGroupTabCounts";
}

bool IsDesktopIconAppearanceFocus(std::string_view focusId) noexcept
{
    return focusId == "desktop.scrollingIconSpacingY" ||
        focusId == "desktop.listRowSpacing" ||
        focusId == "desktop.iconSize" ||
        focusId == "desktop.iconOpacity" ||
        focusId == "desktop.exposedWidgetIconOpacity" ||
        focusId == "desktop.titleOpacity" ||
        focusId == "desktop.titleShadowStrength" ||
        focusId == "desktop.exposedWidgetTitleOpacity" ||
        focusId == "desktop.exposedWidgetTitleShadowStrength" ||
        focusId == "desktop.itemFontSize" ||
        focusId == "desktop.fanTitleFontSize" || focusId == "desktop.titleOverflow" ||
        focusId == "desktop.listFontSize" ||
        focusId == "desktop.fontWeight" ||
        focusId == "desktop.titleLines" || focusId == "desktop.largeFolderTitleLines" || focusId == "desktop.scrollingTitleLines" ||
        focusId == "desktop.shortcutArrow" || focusId == "desktop.groupComponentBadges";
}

} // namespace

SettingsRoute SettingsRoute::ForPage(
    SettingsPage page,
    std::string focusId)
{
    SettingsRoute route;
    route.page = page;
    route.focusId = std::move(focusId);
    return route;
}

SettingsRoute SettingsRoute::ForWidget(
    std::wstring instanceId,
    std::string focusId, std::string surface)
{
    SettingsRoute route;
    route.page = SettingsPage::WidgetSettings;
    route.widgetInstanceId = std::move(instanceId);
    route.widgetSurface = std::move(surface);
    route.focusId = std::move(focusId);
    return route;
}

SettingsRoute CanonicalizeSettingsRoute(SettingsRoute route)
{
    if (route.focusId == "dock.attentionDotSize" || route.focusId == "dock.attentionDotOffset")
        route.page = SettingsPage::AppearanceDesktopIcons;
    if (route.page == SettingsPage::Debug &&
        (route.focusId == "debug.logs" || route.focusId.starts_with("debug.logs.")))
        route.page = SettingsPage::DiagnosticLogs;
    if (route.page == SettingsPage::About && route.focusId == "about.showAdvancedSettings")
    {
        route.page = SettingsPage::RuntimeModules;
        route.focusId.clear();
    }
    const bool requestedThemeOverview = route.page == SettingsPage::AppearanceTheme;
    if ((route.page == SettingsPage::Personalization || route.page == SettingsPage::AppearanceTheme) &&
        route.focusId == "personalization.savedThemes") route.page = SettingsPage::ThemeManager;
    if (route.page == SettingsPage::General &&
        (route.focusId.starts_with("general.quickNavigation") || route.focusId == "general.hotkeys"))
        route.page = SettingsPage::QuickNavigation;
    // Preserve old search and host links after relocating behavior controls.
    if ((route.page == SettingsPage::Personalization ||
         route.page == SettingsPage::AppearanceWidgets) &&
        IsWidgetBehaviorFocus(route.focusId))
        route.page = SettingsPage::WidgetBehavior;
    if ((route.page == SettingsPage::Personalization || route.page == SettingsPage::AppearanceTheme) &&
        route.focusId == "personalization.statusBarTheme")
    {
        route.page = SettingsPage::StatusBar;
        route.focusId = "statusBar.theme";
    }
    if (route.page == SettingsPage::StatusBar &&
        (route.focusId == "statusBar.shellUi" || route.focusId == "statusBar.visibleWindow"))
        route.focusId = "statusBar.theme";
    if ((route.page == SettingsPage::Personalization || route.page == SettingsPage::AppearanceTheme) &&
        route.focusId == "personalization.contextMenu") route.page = SettingsPage::ContextMenu;
    if (route.focusId == "personalization.nativeWidgetScale")
    {
        route.page = SettingsPage::DesktopPages;
        route.focusId = "pages.grid";
    }
    if (route.page == SettingsPage::Home)
    {
        route.page = SettingsPage::General;
        if (route.focusId.empty()) route.focusId = "start.basics";
    }
    if (route.page == SettingsPage::General)
    {
        if (route.focusId == "general.pageNavigation" ||
            route.focusId == "general.pageNavigation.previous" ||
            route.focusId == "general.pageNavigation.next")
        {
            route.page = SettingsPage::DesktopPages;
        }
        else if (route.focusId == "general.softwareDesktop")
        {
            route.page = SettingsPage::Desktop;
            route.focusId = "desktop.softwareDesktop";
        }
        else if (route.focusId == "general.doubleClickHide")
        {
            route.page = SettingsPage::Desktop;
            route.focusId = "desktop.doubleClickHide";
        }
        else if (route.focusId == "general.desktopPassthrough" ||
            route.focusId == "general.desktopPassthrough.enabled")
        {
            route.page = SettingsPage::Desktop;
            route.focusId = "desktop.passthrough";
        }
        else if (route.focusId == "general.desktopPassthrough.hotkey")
        {
            route.page = SettingsPage::Desktop;
            route.focusId = "desktop.passthrough.hotkey";
        }
        else if (route.focusId == "general.floatingDock" ||
            route.focusId == "general.floatingDock.enabled")
        {
            route.page = SettingsPage::Dock;
            route.focusId = "dock.floatingShortcutMode";
        }
        else if (route.focusId == "general.floatingDock.hotkey")
        {
            route.page = SettingsPage::Dock;
            route.focusId = "dock.floatingShortcutMode.hotkey";
        }
    }
    else if (route.page == SettingsPage::Personalization)
    {
        if (route.focusId == "personalization.tabHeight" ||
            route.focusId == "desktop.categoryLayout" ||
            route.focusId == "desktop.tabHeight")
        {
            route.page = SettingsPage::AppearanceDesktopIcons;
            route.focusId = "desktop.categoryLayout";
        }
        else if (route.focusId ==
            "personalization.showCategoryTabCounts" ||
            route.focusId == "personalization.showCounts")
        {
            route.page = SettingsPage::DesktopCategories;
            route.focusId = "desktop.categoryCounts";
        }
        else if (IsCustomThemeFocus(route.focusId))
        {
            route.page = SettingsPage::AppearanceTheme;
        }
        else if (IsWidgetLayoutFocus(route.focusId))
        {
            route.page = SettingsPage::AppearanceWidgets;
        }
        else
        {
            // Personalization remains a compatibility input only. Theme,
            // surface-theme, context-menu, empty, and unknown legacy focus
            // identifiers enter the stable first Appearance leaf.
            route.page = SettingsPage::AppearanceTheme;
        }
    }
    else if (route.page == SettingsPage::DockAndTaskbar)
    {
        route.page = route.focusId.starts_with("taskbar.")
            ? SettingsPage::Taskbar
            : SettingsPage::Dock;
    }
    else if (route.page == SettingsPage::Desktop)
    {
        if (route.focusId.starts_with("desktop.iconBeautify"))
        {
            route.page = SettingsPage::AppearanceIconBeautification;
        }
        else if (route.focusId == "desktop.categoryLayout" ||
            route.focusId == "desktop.tabHeight")
        {
            route.page = SettingsPage::AppearanceDesktopIcons;
            route.focusId = "desktop.categoryLayout";
        }
        else if (route.focusId == "desktop.categories" ||
            route.focusId.starts_with("desktop.categoryRules") ||
            route.focusId == "desktop.category.add" ||
            route.focusId == "desktop.categoryCounts")
        {
            route.page = SettingsPage::DesktopCategories;
        }
        else if (IsDesktopIconAppearanceFocus(route.focusId))
        {
            route.page = SettingsPage::AppearanceDesktopIcons;
        }
    }
    else if (route.page == SettingsPage::DesktopCategories &&
        (route.focusId == "desktop.categoryLayout" ||
            route.focusId == "desktop.tabHeight"))
    {
        route.page = SettingsPage::AppearanceDesktopIcons;
        route.focusId = "desktop.categoryLayout";
    }
    // Retain old focus aliases while moving the shared layout control.
    if ((route.page == SettingsPage::Desktop ||
         route.page == SettingsPage::AppearanceDesktopIcons ||
         route.page == SettingsPage::AppearanceWidgets) &&
        (route.focusId == "desktop.spacing" || route.focusId == "desktop.iconSpacing"))
        route.page = SettingsPage::AppearanceDesktopIcons;
    if (route.page == SettingsPage::Dock && route.focusId == "dock.suppressSystemTaskbar")
    { route.page = SettingsPage::Taskbar; route.focusId = "taskbar.displayMode"; }

    // Relocate presentation only. Keep stable field IDs for old menus,
    // search results, host IPC and navigation history.
    if (route.page != SettingsPage::WidgetSettings && route.page != SettingsPage::LargeIcon)
    {
        const std::string_view focus = route.focusId;
        if (focus.starts_with("personalization.windowPinBorder."))
            route.page = SettingsPage::AppearanceDesktopIcons;
        else if (!requestedThemeOverview &&
            (focus == "personalization.quickNavigationTheme" || focus == "personalization.quickNavTheme" ||
            focus == "quickNav.layout" || focus.starts_with("quickNav.layout.") ||
            focus.starts_with("quickNav.color.") || focus.starts_with("quickNav.colors.")))
            route.page = SettingsPage::QuickNavigation;
        else if (focus == "personalization.font" || focus == "personalization.tooltipFontSize")
            route.page = SettingsPage::AppearanceDesktopIcons;
        else if (focus == "personalization.cornerRadius" || focus == "personalization.barHeight")
            route.page = SettingsPage::AppearanceDesktopIcons;
        else if (focus == "personalization.luaWidgetRowHeight")
            route.page = SettingsPage::AppearanceDesktopIcons;
        else if (focus == "personalization.widgetTransformCursors")
            route.page = SettingsPage::WidgetBehavior;
        else if (focus == "desktop.spacing" || focus == "desktop.iconSpacing" ||
            focus == "desktop.scrollingIconSpacingY" || focus == "desktop.listRowSpacing")
            route.page = SettingsPage::AppearanceDesktopIcons;
        else if (focus == "desktop.categoryLayout" || focus == "desktop.tabHeight" || focus == "personalization.tabHeight")
        {
            route.page = SettingsPage::AppearanceDesktopIcons;
            route.focusId = "desktop.categoryLayout";
        }
        else if (route.page == SettingsPage::AppearanceWidgets)
            route.page = SettingsPage::AppearanceTheme;
    }
    if (route.page == SettingsPage::DesktopStyle)
    {
        const std::pair<std::string_view, std::string_view> moved[] = {
            {"desktopStyle.dock.showOnlyWhenSummoned", "dock.showOnlyWhenSummoned"},
            {"desktopStyle.dock.edgeSwipe", "dock.floatingEdgeSwipeEnabled"},
            {"desktopStyle.dock.edgeRevealGesture", "dock.edgeRevealGesture"},
            {"desktopStyle.dock.showWindowPreviews", "dock.showWindowPreviews"},
            {"desktopStyle.dock.lastMonitorUseHomeSize", "dock.lastMonitorUseHomeSize"},
            {"desktopStyle.animation.hover", "animation.hover"},
            {"desktopStyle.animation.launch", "animation.launch"},
        };
        for (const auto& [oldId, newId] : moved)
            if (route.focusId == oldId)
            { route.page = SettingsPage::Dock; route.focusId = newId; break; }
        if (route.focusId == "desktopStyle.taskbar.appearance")
        { route.page = SettingsPage::Taskbar; route.focusId = "taskbar.theme"; }
    }
    return route;
}

bool SettingsRoute::IsValid() const noexcept
{
    switch (page)
    {
    case SettingsPage::Home:
    case SettingsPage::General:
    case SettingsPage::Personalization:
    case SettingsPage::Desktop:
    case SettingsPage::DockAndTaskbar:
    case SettingsPage::Widgets:
    case SettingsPage::WidgetSettings:
    case SettingsPage::BackupAndData:
    case SettingsPage::About:
    case SettingsPage::DeveloperTools:
    case SettingsPage::Debug:
    case SettingsPage::Dock:
    case SettingsPage::Taskbar:
    case SettingsPage::DesktopCategories:
    case SettingsPage::AppearanceTheme:
    case SettingsPage::AppearanceWidgets:
    case SettingsPage::AppearanceDesktopIcons:
    case SettingsPage::AppearanceIconBeautification:
    case SettingsPage::DesktopPages:
    case SettingsPage::AnimationPerformance:
    case SettingsPage::LargeIcon:
    case SettingsPage::Calendar:
    case SettingsPage::ContextMenu:
    case SettingsPage::StatusBar:
    case SettingsPage::DesktopStyle:
    case SettingsPage::WidgetBehavior:
    case SettingsPage::ThemeManager:
    case SettingsPage::RuntimeModules:
    case SettingsPage::AgentOperations:
    case SettingsPage::IconLibrary:
    case SettingsPage::QuickNavigation:
    case SettingsPage::ScreenTime:
    case SettingsPage::GameMode:
    case SettingsPage::DiagnosticLogs:
    case SettingsPage::DesktopContentStorage:
        break;
    default:
        return false;
    }

    if (page == SettingsPage::LargeIcon)
        return !itemKey.empty() && widgetInstanceId.empty();
    if (page == SettingsPage::IconLibrary || page == SettingsPage::AppearanceIconBeautification) return widgetInstanceId.empty();
    if (!itemKey.empty())
        return page == SettingsPage::Widgets && focusId == "widgets.permissions" && widgetInstanceId.empty();
    if (page == SettingsPage::WidgetSettings)
        return !widgetInstanceId.empty() && (widgetSurface.empty() || widgetSurface == "desktop" ||
            widgetSurface == "dock" || widgetSurface == "statusBar");
    return widgetInstanceId.empty();
}

std::string_view SettingsPageKey(SettingsPage page) noexcept
{
    switch (page)
    {
    case SettingsPage::Home: return "home";
    case SettingsPage::General: return "general";
    case SettingsPage::Personalization: return "personalization";
    case SettingsPage::Desktop: return "desktop";
    case SettingsPage::DockAndTaskbar: return "dock-and-taskbar";
    case SettingsPage::Widgets: return "widgets";
    case SettingsPage::WidgetSettings: return "widget-settings";
    case SettingsPage::BackupAndData: return "backup-and-data";
    case SettingsPage::About: return "about";
    case SettingsPage::DeveloperTools: return "developer-tools";
    case SettingsPage::Debug: return "debug";
    case SettingsPage::Dock: return "dock";
    case SettingsPage::Taskbar: return "taskbar";
    case SettingsPage::DesktopCategories: return "desktop-categories";
    case SettingsPage::AppearanceTheme: return "appearance-theme";
    case SettingsPage::AppearanceWidgets: return "appearance-widgets";
    case SettingsPage::AppearanceDesktopIcons:
        return "appearance-desktop-icons";
    case SettingsPage::AppearanceIconBeautification:
        return "appearance-icon-beautification";
    case SettingsPage::DesktopPages: return "desktop-pages";
    case SettingsPage::AnimationPerformance: return "animation-performance";
    case SettingsPage::LargeIcon: return "large-icon";
    case SettingsPage::Calendar: return "calendar";
    case SettingsPage::ContextMenu: return "context-menu";
    case SettingsPage::StatusBar: return "status-bar";
    case SettingsPage::DesktopStyle: return "desktop-style";
    case SettingsPage::WidgetBehavior: return "widget-behavior";
    case SettingsPage::ThemeManager: return "theme-manager";
    case SettingsPage::RuntimeModules: return "runtime-modules";
    case SettingsPage::AgentOperations: return "agent-operations";
    case SettingsPage::IconLibrary: return "icon-library";
    case SettingsPage::QuickNavigation: return "quick-navigation";
    case SettingsPage::ScreenTime: return "screen-time";
    case SettingsPage::GameMode: return "game-mode";
    case SettingsPage::DiagnosticLogs: return "diagnostic-logs";
    case SettingsPage::DesktopContentStorage: return "desktop-content-storage";
    }
    return "home";
}

} // namespace snowdesktop
