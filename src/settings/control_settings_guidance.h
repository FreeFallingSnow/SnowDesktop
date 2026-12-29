#pragma once

#include "settings_ipc_values.h"
#include <array>
#include <string_view>
#include <utility>

namespace snowdesktop::control_settings::guidance
{
using Description = std::pair<std::string_view, std::string_view>;

template<class T>
inline constexpr auto Fields = std::array<Description, 0>{};

// Every member of a documented reflected type has a matching description.
// Keep descriptions at the semantic owner, so repeated theme/property types
// inherit the same explanation in every target that embeds them.
template<class T>
consteval bool CoversFields()
{
    auto names = settings_ipc::Fields<T>::Names;
    for (std::size_t index = 0; index < Fields<T>.size(); ++index)
    {
        const auto comma = names.find(',');
        auto name = names.substr(0, comma);
        const auto first = name.find_first_not_of(" \t\r\n");
        const auto last = name.find_last_not_of(" \t\r\n");
        if (first == std::string_view::npos)
            return false;
        name = name.substr(first, last - first + 1);
        const auto& [key, description] = Fields<T>[index];
        if (!name.starts_with("v.") || name.substr(2) != key || description.empty())
            return false;
        names = comma == std::string_view::npos ? std::string_view{} : names.substr(comma + 1);
    }
    return names.empty();
}

template<>
inline constexpr auto Fields<SettingsValues> = std::to_array<Description>({
    {"personalization", "Shared visual and interaction defaults. A surface or component with an independent theme can override them."},
    {"dock", "Dock layout and Windows taskbar integration. Windows shell actions can finish asynchronously."},
    {"navigation", "Quick Navigation shortcut, search engines, desktop views, favorites, layout and colors."},
    {"general", "Application-wide desktop, language, animation, status bar, calendar and menu preferences."},
    {"category", "Desktop file classification and the shared appearance of category tabs."},
    {"desktop", "Desktop-grid item metrics, title presentation and icon effects stored with the desktop layout."},
});

// See ResolvePageItemVisualMetrics, ApplyIconSpacingToPage and the
// layout-backed setters in app_page_grid.cpp for these coupled values.
template<>
inline constexpr auto Fields<DesktopDisplaySettings> = std::to_array<Description>({
    {"dockEnabled", "Mirrors the shared Dock enable switch. Change general.dockEnabled to control the Dock."},
    {"iconSpacingScale", "Changes the shared desktop layout spacing, including gaps around components and gaps in fixed collection previews. The grid solver clamps the gaps to preserve room for an icon and its title. At fixed page dimensions the icon baseline uses default spacing. To give the icon rows more breathing room in a fixed large-folder collection, use largeFolderTitleLines for one-line captions."},
    {"scrollingIconSpacingYScale", "Changes vertical separation in scrolling icon grids. The viewport uses icon and title height as its row-content baseline, then adds spacing."},
    {"listRowSpacingScale", "Changes row spacing in the applicable scrolling list views. List icon size and caption font are controlled separately by desktop.itemIconSizeScale and desktop.listItemFontSizeCu."},
    {"itemIconSizeScale", "Sets the icon size ratio in whole percentage points (0.50 to 1.30, rounded to 0.01). Reset to 1 for 92% of the former baseline. Existing layouts start at the nearest percentage that preserves their previous size. The baseline uses page columns, rows and the visual work area, reserves space for the collapsed title at desktop.itemFontSizeCu, and uses default grid gaps. Icons are capped to fit the pitch. List rows use a separate compact baseline with the same adjustment."},
    {"iconOpacity", "Sets opacity for ordinary and large icons placed directly on desktop pages. 0.1 is the minimum (10%), 1 (default) preserves normal opacity. Multiplies cut and drag opacity. Labels, selection highlights, icons inside widgets, popups, Dock and Quick Navigation are unaffected."},
    {"exposedWidgetIconOpacity", "Sets opacity for icons visible directly in native desktop widgets, including grids, lists and thumbnails. 0.1 is 10%, 1 (default) keeps normal opacity. Multiplies existing icon opacity such as cut and drag effects. Does not affect labels, selection, pop-ups, fan views, Dock, Quick Navigation or standalone desktop icons."},
    {"titleOpacity", "Multiplies desktop icon label and shadow opacity from 0.1 to 1 (default). Does not fade artwork, selection highlights or widget contents."},
    {"titleShadowStrength", "Scales the existing desktop icon label shadow after titleOpacity. 0 disables it, 1 (default) preserves the theme strength. Does not change icon shadows."},
    {"exposedWidgetTitleOpacity", "Multiplies grid and list icon label and shadow opacity in native desktop widgets from 0.1 to 1 (default). Excludes pop-ups, fan views and widget headers."},
    {"exposedWidgetTitleShadowStrength", "Scales grid and list label shadows in exposed native widgets after exposedWidgetTitleOpacity. 0 disables them, 1 (default) keeps theme strength. Excludes pop-ups and fan views."},
    {"itemFontSizeCu", "Sets the caption size in component units before scaling by the page pitch. Taller collapsed title text reduces the height available to ordinary grid icons. List and fan captions have separate font sizes."},
    {"listItemFontSizeCu", "Sets the caption size for native component list rows in component units. The row layout also considers its compact icon, metadata and list spacing."},
    {"fanTitleFontSizeCu", "Sets the component-unit font size for titles shown by the fan presentation. Desktop-grid and list captions use their own font settings."},
    {"itemFontWeight", "Sets the DirectWrite font weight of item captions in the desktop and component renderers. The UI displays whole percentages relative to 520 (100%) and steps by one percentage point. This field stores the exact weight, independent of caption point size and icon size."},
    {"desktopTitleLines", "Chooses one or two lines for ordinary desktop item captions. The page icon baseline is calculated independently of this line-count choice."},
    {"largeFolderTitleLines", "Chooses one or two lines for item captions in fixed large-folder collection grids with titles visible. One line shortens the title area and distributes the freed height between rows and at both outer edges, including above the first row. Icon size, row centers and grid capacity stay the same. Scrolling icon grids use scrollingTitleLines."},
    {"scrollingTitleLines", "Chooses one or two lines in scrolling icon-grid captions. List mode uses its own row text layout."},
    {"shortcutArrowMode", "Controls the shortcut overlay on shell items that are links. 0 shows it on non-application shortcuts, 1 hides it on all shortcuts, and 2 shows it on all shortcuts. Steam and Epic Games launch links count as applications."},
    {"iconBeautify", "Global treatment for ordinary icons and their loading placeholders on supported surfaces. The loading glyph keeps its native proportions within the styled plate. Individual icon appearance can inherit or override the treatment of the loaded icon, and file thumbnails have a separate participation switch."},
    {"titleEllipsis", "Enables ellipsis trimming in title layouts when the full caption exceeds the available text area."},
    {"groupComponentBadges", "Shows component-type badges on eligible item icons in a group. The renderer only draws badges for supported component types."},
    {"beautifyFileThumbnails", "Includes rendered file thumbnails in the global icon beautification treatment. The icon appearance settings still determine the treatment."},
    {"iconShadows", "Independent drop-shadow settings for ordinary icons by surface, Dock task thumbnail badges, and the subject inside a beautified icon."},
});

template<>
inline constexpr auto Fields<IconShadowSettings> = std::to_array<Description>({
    {"fan", "Enable shadows for icons in the fan presentation."},
    {"dock", "Enable shadows for Dock item icons."},
    {"exposedWidget", "Enable shadows for icons drawn in expanded desktop components."},
    {"desktop", "Enable shadows for ordinary icons on the desktop grid."},
    {"popup", "Enable shadows for item icons in a native component popup."},
    {"quickNavigation", "Enable shadows for icons in Quick Navigation."},
    {"subject", "Enable the shadow for the foreground subject inside a beautified icon."},
    {"fanStrength", "Set shadow strength for fan icons when fan shadows are enabled."},
    {"dockStrength", "Set shadow strength for Dock icons when Dock shadows are enabled."},
    {"exposedWidgetStrength", "Set shadow strength for icons in expanded components when their shadows are enabled."},
    {"desktopStrength", "Set shadow strength for desktop grid icons when desktop shadows are enabled."},
    {"popupStrength", "Set shadow strength for popup icons when popup shadows are enabled."},
    {"quickNavigationStrength", "Set shadow strength for Quick Navigation icons when their shadows are enabled."},
    {"subjectStrength", "Set shadow strength for the extracted icon subject when subject shadows are enabled."},
    {"dockThumbnailBadge", "Enable the drop shadow behind the application badge at the lower right of each Dock task thumbnail. The default is on. This setting applies when the Dock shows separate window thumbnails and works independently of the ordinary Dock icon shadow."},
    {"dockThumbnailBadgeStrength", "Set the Dock task thumbnail badge shadow strength as a percentage from 20 to 200, with 100 as the default. The saved strength takes effect when dockThumbnailBadge is enabled."},
});

template<>
inline constexpr auto Fields<widget_runtime::WidgetHostAppearancePatch> = std::to_array<Description>({
    {"followPersonalization", "Choose whether the component inherits shared personalization. Custom host appearance takes effect when the component uses independent appearance."},
    {"presetId", "Select the component's host surface appearance preset. The component instance and the saved theme binding determine which appearance is effective."},
    {"backgroundColor", "Set the independent host panel's background color. This changes the surface beneath the component's Lua-rendered content."},
    {"borderColor", "Set the independent host panel border color. The border must have a visible width and opacity."},
    {"backgroundOpacity", "Set opacity of the host surface background in the independent appearance. A selected preset and gradient determine which paint is used."},
    {"borderOpacity", "Set opacity of the host panel border. The border color and width are independent settings."},
    {"borderWidth", "Set thickness of the host panel border rather than stroke widths inside Lua-rendered content."},
    {"edgeHighlightEnabled", "Enable the host panel's highlighted edge. Its strength, width and light parameters are independently configurable."},
    {"edgeHighlightWidth", "Set the width of the host edge highlight when enabled."},
    {"edgeHighlightStrength", "Set the intensity of the host edge highlight when enabled."},
    {"edgeLight", "Set directional light, glow and shadow parameters used by the host edge effect."},
    {"gradientEndOpacity", "Set the opacity at the end of the legacy host panel gradient. A custom panel gradient defines its own stop opacities."},
    {"glassEnabled", "Request the host panel's glass material for the independent component appearance."},
    {"acrylicEnabled", "Request acrylic material for the independent host surface."},
    {"contentTheme", "Override the host foreground theme supplied to this component. Use it to choose text and foreground contrast independently of the panel paint."},
    {"clearContentTheme", "Remove the foreground theme override so the component uses the inherited foreground theme."},
    {"panelGradient", "Set the host panel gradient, including its angle, interval and stops. This changes the host surface and leaves any Lua-drawn background under the component's control."},
});


template<>
inline constexpr auto Fields<animation::SpeedOverrides> = std::to_array<Description>({
    {"popup", "Sets the speed of surfaces that follow the popup animation setting, such as collections, folders, component panels, and Quick Navigation without a Dock anchor. -1 inherits animationSpeed, or choose a preset from 0 to 5."},
    {"windowTransition", "Sets the speed of SnowDesktop's window minimize and restore effects, including Dock-anchored Quick Navigation. -1 inherits animationSpeed, or choose a preset from 0 to 5."},
    {"contextMenu", "Sets the speed of context submenu and component preview animations. It applies when opening a submenu or a component preview. -1 inherits animationSpeed, or choose a preset from 0 to 5."},
});

template<>
inline constexpr auto Fields<diagnostics::Retention> = std::to_array<Description>({
    {"dumpCount", "Maximum number of nonempty application and Windows dumps retained together in this profile. Newer files take priority. Applies only during automatic cleanup."},
    {"dumpMiB", "Combined dump size budget in MiB during automatic cleanup. The newest unexpired nonempty dump is kept even when it exceeds the entire budget."},
    {"dumpDays", "Age limit in days since last modification during automatic cleanup. Zero disables expiration. A positive age limit also applies to the newest dump."},
    {"logMiB", "Rotate the runtime log before the next write once it reaches this many MiB. Keep one previous log. This applies to all runtime log levels, independently of dump cleanup and detailed logging. Crash text uses a separate file."},
    {"automatic", "Apply dump limits after successful dump creation and during background maintenance. Disabled skips automatic deletion including empty dumps. Manual clearing and archive export remain available. This does not affect dump capture or text logs."},
});

template<>
inline constexpr auto Fields<GeneralSettings> = std::to_array<Description>({
    {"agentOperationsEnabled", "Allows local agent requests when enabled by the user in Settings > Agent Operations. This value is read-only over the control interface. Turning it off denies new requests and cancels private input, capture and demo export."},
    {"steamShowRunningStatus", "Shows SnowDesktop as running in Steam when a compatible bridge connects. If the connection fails or is lost, SnowDesktop retries after 30 seconds with a fresh bridge process. Turning this off stops the running-status bridge and automatic invitation acceptance. Explicit Steam joins still work when idle or hosting alone."},
    {"steamRoomVisible", "Shows the Steam room card while idle and keeps the service listening in the background when Steam running status is enabled and the bridge is available. The card always appears while in a room so you can leave. Leaving restores the saved visibility preference. Friend invitations can automatically join a room when idle or hosting alone. For reciprocal invitations within 15 seconds, the lower Steam ID keeps its room. Connected pairs stay together."},
    {"runtimeModules", "Controls which optional runtime modules may load. Use runtime-services for their actual state."},
    {"diagnosticLogModules", "Selects which diagnostic modules emit detailed logs. The mask is saved in the active data profile and can also be changed in Advanced Settings > Detailed Logs. Warnings and errors are recorded regardless of this mask. Unknown flag bits are rejected."},
    {"diagnosticRetention", "Controls crash dump cleanup and runtime log rotation for the active data profile. Limits apply on the next corresponding file operation."},
    {"autoStartEnabled", "Reports the Windows logon-task state. Use the set-auto-start action to change it."},
    {"autoStartPriority", "Reports the enabled shared Windows logon task priority from 0 to 10, or -1 when unavailable. Use set-auto-start-priority to select 7 (Low), 1 (High), or 0 (Realtime). Windows checks task write access. If an elevated update is denied, SnowDesktop can repair its task's access list for the same account. The change takes effect on the next logon launch and follows the task when the selected installation changes. Realtime can reduce system responsiveness."},
    {"softwareDesktopEnabled", "Enables SnowDesktop's desktop presentation. Turning it off restores normal Windows desktop operation."},
    {"dockContentStorageEnabled", "Independent Dock preference. A mapped folder in the Dock or a Dock group also stores its top-level desktop entrance. A shortcut moves without its target. A directory moves as a unit and its mappings follow the final path. While storage is active, exclusively pinned standard Windows desktop icons are hidden in Explorer and retained by identity. Mappings keep the desktop icon. Removing the last stored owner restores the prior visibility unless the user changed it. Dock storage is also active while nativeStorageWidgetsEnabled is on, which preserves this preference for later. When enabled, the software desktop combines the Windows desktops and the additional folder. Dock and Dock component members move to that folder. Files outside the active storage scopes return to the personal desktop. Disabling both scopes returns managed content to the personal desktop. Maintenance compares same-named ordinary files across the additional folder and a Windows desktop byte for byte. Identical copies are merged via the Recycle Bin, retaining the collected copy in storage or otherwise the desktop copy. A public desktop original always stays and the redundant stored copy loses its Dock ownership. Existing mappings and favorites follow the survivor. Unverifiable copies are not recycled. Different files can share a name in separate folders. A move into an occupied path uses an available name. Personal and public desktops are never merged with each other. Defaults to false."},
    {"nativeStorageWidgetsEnabled", "Beta. Recommend the software desktop for organizing files in widgets without moving them. Only enable this option when the user explicitly needs storage widgets on the Windows desktop. Moves eligible desktop files owned by Collections and Desktop Files (including group members) into the configured Dock storage directory, enables effective Dock storage, and displays storage components on the Windows desktop when the software desktop is off. Folder Mappings move only their top-level Windows desktop entrance into storage. A mapped desktop folder moves as a unit. A desktop shortcut moves without its target. Other source folders stay in place. References follow the actual destination on storage and restore. Collected standard Windows icons use their Shell identity instead of a file. Their Windows desktop entrances are hidden while stored and restored on release unless visibility was changed separately. Both desktops share the same components, members and settings with independent placements and sizes. Disabling hides their native views and returns files to the personal desktop unless still owned by independently enabled Dock storage. Switching desktops alone never changes ownership. The same collision and duplicate rules as dockContentStorageEnabled apply. Defaults to false."},
    {"dockContentStorageDirectory", "Absolute additional content folder read together with the Windows desktop when desktop content storage is enabled. Change the location after disabling storage and allowing its files to return. The settings picker selects its parent and uses the fixed subfolder SnowDesktopOutSide. A newly configured destination must be outside the Windows desktop folders and must be absent or empty. An empty string selects SnowDesktopOutSide in Windows Documents."},
    {"demoModeEnabled", "Uses synthetic presentation data for demos. This setting changes what the desktop can display."},
    {"doubleClickHideDesktop", "Lets a double-click on free desktop space toggle desktop item visibility. A placement drag temporarily shows hidden items and restores manual hiding when the drag ends."},
    {"desktopIdleHideEnabled", "Hides desktop items after the configured idle delay. Turning this off shows items hidden by inactivity. Placement drags show hidden items and restart the idle countdown after the drag."},
    {"desktopIdleHideDelaySeconds", "Sets how many seconds without input on the SnowDesktop desktop and its panels must elapse before desktop items are hidden. Input in other applications leaves the countdown running. Pauses and active desktop interactions restart the countdown when they end."},
    {"desktopIdleHideAutoRestore", "Defaults to on. Shows items hidden by inactivity when the pointer moves over the desktop or when idle hiding is paused. When off, double-click an empty spot to show them manually. Placement drags can still reveal items."},
    {"desktopIdleHidePauseWithWindows", "Pauses desktop idle hiding while qualifying windows are present. Applies only when idle hiding is enabled."},
    {"screenTimeEnabled", "Collects local screen-time statistics. Turning it off stops collection and preserves history."},
    {"softwareDesktopHotkeyEnabled", "Registers the configured shortcut for enabling or disabling the software desktop."},
    {"softwareDesktopHotkeyModifiers", "Sets the Windows modifier mask for the software desktop hotkey. Change alongside its virtual key if replacing the chord."},
    {"softwareDesktopHotkeyVirtualKey", "Sets the Windows virtual key for the software desktop hotkey."},
    {"forceRestartHotkeyEnabled", "Registers the configured emergency restart shortcut."},
    {"forceRestartHotkeyModifiers", "Sets the Windows modifier mask for the emergency restart shortcut."},
    {"forceRestartHotkeyVirtualKey", "Sets the Windows virtual key for the emergency restart shortcut."},
    {"desktopPassthroughHotkeyEnabled", "Enables the shortcut that switches desktop and Dock input temporarily to passthrough. The active state is transient."},
    {"desktopPassthroughHotkeyModifiers", "Sets the Windows modifier mask for the passthrough shortcut."},
    {"desktopPassthroughHotkeyVirtualKey", "Sets the Windows virtual key for the passthrough shortcut."},
    {"desktopPassthroughHoldAltEnabled", "Defaults to off. Hold Left Alt on an empty wallpaper area to let Windows deliver mouse input to the desktop underneath. SnowDesktop, its widgets, and Dock remain visible. Items and drags that started on SnowDesktop keep their usual input. This operates independently of the desktop passthrough toggle shortcut."},
    {"pageNavigationKeyboardEnabled", "Enables desktop page-switching keyboard shortcuts."},
    {"pageNavigationPreviousModifiers", "Sets the Windows modifier mask for switching to the previous desktop page."},
    {"pageNavigationPreviousVirtualKey", "Sets the Windows virtual key for switching to the previous desktop page."},
    {"pageNavigationNextModifiers", "Sets the Windows modifier mask for switching to the next desktop page."},
    {"pageNavigationNextVirtualKey", "Sets the Windows virtual key for switching to the next desktop page."},
    {"quickNavTheme", "Sets the legacy Quick Navigation theme selection used by the surface resolver. 0 is dark, 1 light, 2 dark acrylic and 3 light acrylic. The acrylic choices use the shared neutral panel tint and opacity with the Quick Navigation border and blur settings."},
    {"collectionPopupTheme", "Sets the legacy collection popup theme selection used by the surface resolver. 0 is dark, 1 light, 2 dark acrylic and 3 light acrylic. The acrylic choices use the shared neutral panel tint and opacity with the collection popup edge treatment."},
    {"dockEnabled", "Turns the SnowDesktop Dock on or off. This is the writable source for the desktop.dockEnabled projection. Clearing all display-scope checkboxes turns Dock off after confirmation. Turning Dock back on with this switch restores the saved selection."},
    {"calendarDisplay", "Configures the calendar shown by built-in calendar displays and compatible Lua component data."},
    {"language", "Sets the UI language to an installed locale or system. The AI guidance remains in English."},
    {"font", "Selects the application UI font package and family. The selected font is applied after restart."},
    {"animationMode", "Sets the application animation policy. 0 follows system accessibility, 1 enables animations, and 2 disables them."},
    {"popupAnimationEffect", "Selects the general popup effect, including Dock content popups and desktop widget panels. 0 disables the effect, 1 fades, and 2 scales. Bar panels use barPopupAnimationEffect separately."},
    {"barPopupAnimationEffect", "Selects the opening and closing effect for SnowDesktop system panels on the status bar and widget panels launched from the status bar or Dock widget area. 0 disables the effect, 1 fades, 2 scales, and 3 slides from and back to the bar (default). The global animation mode and popup speed apply. Dock content popups, desktop widget panels and Windows-owned flyouts are outside this setting."},
    {"animationSpeed", "Selects the shared animation duration preset. The runtime derives a duration multiplier from this index."},
    {"animationSpeedOverrides", "Overrides the shared animation duration preset for individual SnowDesktop animation scenes. Each scene inherits animationSpeed by default. The global animation mode still controls whether effects play."},
    {"contextMenuSubmenuEffect", "Selects the opening animation for SnowDesktop context submenus and component previews in any menu style. 0 opens immediately, 1 slides down through a fixed top boundary, and 2 fades in at the final position. New profiles default to 1 on Windows 11 and 2 on Windows 10. Older profiles without this field use 0. The global animation mode determines whether it plays. The contextMenu speed override controls both durations and inherits animationSpeed when set to -1."},
    {"widgetHoverExpandEffect", "Selects the animation for expanding a component on hover. It only applies to components configured for hover expansion."},
    {"widgetHoverVisibilityEffect", "Selects the animation when a hover-only component appears or disappears. 0 disables the transition and 1 fades."},
    {"animationFrameLimit", "Sets a requested animation frame cap of 30, 60 or 120 FPS. 0 leaves the cap automatic, and power-saving preferences can reduce the effective rate."},
    {"animationEnergySaver", "Lets the runtime lower the effective animation frame limit while system Energy Saver is active."},
    {"animationOnBattery", "Enables the battery-dependent animation frame-limit policy."},
    {"quickNavigationAppearance", "Selects the independent appearance of Quick Navigation if it overrides the shared appearance."},
    {"collectionPopupAppearance", "Selects the independent appearance of native collection popups if they override the shared appearance."},
    {"globalQuickNavigationAppearance", "Stores the material snapshot used for Quick Navigation when a global theme binding supplies one."},
    {"globalCollectionPopupAppearance", "Stores the material snapshot used for collection popups when a global theme binding supplies one."},
    {"tooltipAppearanceOverride", "Overrides tooltip appearance when enabled. Otherwise the tooltip resolver uses collection popup appearance."},
    {"barPanelAppearanceOverride", "Overrides appearance for the relevant bar panels when enabled."},
    {"shellExtensions", "Configures optional Windows Shell context menu extension visibility, placement and per-location overrides. Built-in archive, Start pin, Quick access, Favorites, Windows Display and Personalization commands appear in their applicable main menus and are excluded from extension management."},
    {"statusBar", "Configures the SnowDesktop status bar and its built-in control center, indicators and appearance."},
    {"contextMenuExpandQuickActions", "Expands the quick actions in supported SnowDesktop context menus."},
    {"contextMenuHidePageManagement", "Hides the page management entry from the desktop context menu."},
    {"contextMenuHideMoreManagement", "Hides the additional management commands in the desktop context menu."},
    {"tooltipFontSize", "Sets the native tooltip font size before host scaling. Tooltip material is controlled separately."},
    {"gridPreviewHotkeyEnabled", "Enables the desktop grid overlay shortcut. It is a visual preview of the grid."},
    {"gridPreviewHotkeyModifiers", "Sets the Windows modifier mask for the desktop grid preview shortcut."},
    {"gridPreviewHotkeyVirtualKey", "Sets the Windows virtual key for the desktop grid preview shortcut."},
    {"touchSimulationEnabled", "Enables system-wide mouse-to-touch simulation while the binding is held. Physical mouse movement and buttons are intercepted during conversion. Aim with the separate pointer, click or drag with the left button for touch, and scroll to pinch. The enabled setting is restored at startup."},
    {"touchSimulationModifiers", "Sets the Windows MOD_* mask of modifiers to hold with the main key or mouse button. A standalone modifier is recorded as the virtual key itself, so its own mask bit must be omitted. Change together with touchSimulationKey when replacing a binding."},
    {"touchSimulationKey", "Sets the Windows virtual-key code of the held trigger. Keyboard keys and the right, middle and two extended mouse buttons are supported. The default is Right Shift (161). Set the key and modifiers to zero and disable simulation to clear the binding."},
    {"showDesktopOnWallpaperClick", "Enabled by default. Lets a middle-click on empty SnowDesktop wallpaper invoke Windows Show Desktop, including while desktop icons are hidden. Open menus and collection popups can take priority. Folder previews reserve their displayed area, and empty wallpaper outside a preview remains available. Holding the Windows key while starting a wallpaper middle-click lets the gesture finish when you release the Windows key first. The middle-click can hide visible app windows or restore windows observed during Show Desktop. It does nothing when neither is available. Windows owns the shared Show Desktop state used by Win+D."},
    {"nativeWindowSlideAnimationEnabled", "Selects the animation used when Show Desktop hides or restores windows. True is the default and selects sliding through the screen edge. False follows the configured minimize animation, including the Dock effect when available. The wallpaper middle-click setting independently controls that entry. Custom effects require the animation policy, the window-minimize runtime module, and a live Explorer integration using matching Microsoft PDB symbols. Until that integration is ready, Windows handles Show Desktop with its current animation settings. The Animation and Performance page shows the symbol status. Administrator windows require current, authorized administrator window support when the desktop host runs normally."},
    {"gameMode", "Configures transient game mode. Desktop components display static masks. Dock widget regions and status bar information can also be masked. The host pauses data subscriptions for fully masked components and reclaims hidden desktop render surfaces while preserving component state."},
    {"nativeDesktopArrangeByRows", "Controls the direction of the native desktop tray arrangement. True fills rows from left to right and scans loose SnowDesktop icons in row order. False fills columns from top to bottom and is the default. The optional nativeDesktopArrangeSplitRows setting applies only to row arrangement. Application control saves this preference for future arrangement requests. Queued requests keep their original preferences."},
    {"nativeDesktopArrangeStartNewLine", "Starts each nonempty group on a new row or column in the native desktop tray arrangement. Defaults to true. The direction follows nativeDesktopArrangeByRows. With split rows, groups start on the next row in the current section or on the first row of the next section if needed. Application control saves this preference for future arrangement requests. Queued requests keep their original preferences."},
    {"nativeDesktopArrangeSplitRows", "With nativeDesktopArrangeByRows enabled, fills rows in the left section of each monitor, then rows in the right section, leaving one empty column between them. In the right section, each row ends at the rightmost grid column and keeps the icons in left-to-right order. Monitors with fewer than three columns use a single section. Defaults to false. Application control saves this preference for future arrangement requests. Queued requests keep their original preferences."},
});

template<>
inline constexpr auto Fields<GameModeSettings> = std::to_array<Description>({
    {"hotkeyModifiers", "Sets the Windows MOD_* modifier mask for toggling game mode. Set together with hotkeyVirtualKey."},
    {"hotkeyVirtualKey", "Sets the Windows virtual key for the system-wide toggle. Zero clears the binding. A manual toggle during automatic game mode overrides it until that application loses the foreground."},
    {"automatic", "Enables automatic game mode while a listed game or eligible fullscreen application is in the foreground. Defaults to off."},
    {"anyFullscreen", "Includes foreground fullscreen applications when automatic game mode is enabled. Applications in fullscreenExclusions are exempt from this trigger. Defaults to off."},
    {"maskDockWidgets", "Enabled by default. Pauses Dock widgets and masks their regions in game mode, including in a merged bar."},
    {"maskStatusInformation", "Enabled by default. Pauses status bar information and masks its regions in game mode. Adjacent masked information and Dock widget regions on the left of a merged bar share one clickable mask. Game mode temporarily hides Lua floating windows regardless of this setting. Their widget instances remain active."},
    {"games", "Contains up to 128 absolute Windows executable paths. A matching foreground game activates automatic game mode in any window mode. The paths must be unique and absent from fullscreenExclusions."},
    {"fullscreenExclusions", "Contains up to 128 unique absolute Windows executable paths exempt from the anyFullscreen trigger. Use games for apps that should trigger in any window mode."},
    {"reclaimResources", "Selects Reduce resource usage when true, or Standard when false. Defaults to false. After game mode stays active for about three seconds, the host discards unused widget render caches and asks Direct2D to release unused resources. With both bar masks enabled it also trims unused DXGI driver buffers. Widget state and live image sources are retained. The next draw may rebuild caches."},
});

template<>
inline constexpr auto Fields<PersonalizationSettings> = std::to_array<Description>({
    {"widgetBgR", "Sets the red component of panel background paint from 0 to 1. The surface preset and overrides determine where it is used."},
    {"widgetBgG", "Sets the green component of panel background paint from 0 to 1. The surface preset and overrides determine where it is used."},
    {"widgetBgB", "Sets the blue component of panel background paint from 0 to 1. The surface preset and overrides determine where it is used."},
    {"widgetBorderR", "Sets the red component of the host panel outline from 0 to 1."},
    {"widgetBorderG", "Sets the green component of the host panel outline from 0 to 1."},
    {"widgetBorderB", "Sets the blue component of the host panel outline from 0 to 1."},
    {"widgetAlpha", "Sets base panel opacity from 0 to 1 and the start opacity for the legacy gradient. A custom panel gradient has its own stop opacities. Independent component appearance can replace it."},
    {"widgetBorderAlpha", "Sets outline opacity from 0 to 1 independently of panel opacity and edge highlights."},
    {"widgetBorderWidth", "Sets the host panel outline width in logical pixels. It is separate from the edge highlight width."},
    {"widgetEdgeHighlightEnabled", "Enables the two-sided edge reflection for the host surface. Its width, intensity and directional light terms are separate."},
    {"widgetEdgeHighlightWidth", "Sets the thickness of the enabled edge reflection in logical pixels."},
    {"widgetEdgeHighlightStrength", "Sets the intensity of the enabled edge reflection from 0 to 1."},
    {"edgeLight", "Configures the direction, width, glow and shadows of the edge reflection."},
    {"gradientEndA", "Sets end opacity for the legacy panel gradient. A custom panel gradient uses explicit stop opacity."},
    {"nativeWidgetScale", "Read-only legacy percent used with Explorer icon spacing until a Windows display role has an explicit grid. Use pages.nativePages to discover the occupied roles and edit columns and rows on the corresponding page."},
    {"barHeight", "Sets the nominal height of the native component title and action strip before layout scaling."},
    {"scrollableTitleBarOnTop", "Enables the top title bar layout where scrollable native components support it. Per-component collapse and hover expansion apply only to eligible top bars."},
    {"widgetTransformCursors", "Shows the native transform cursors on supported component resize and move handles."},
    {"categorizedTabHeight", "Sets the nominal height of native category tab strips before component scaling."},
    {"luaWidgetContentRowHeight", "Sets the default row metric used by Lua component layouts that consume the host row height."},
    {"showCategoryTabCounts", "Shows item counts on supported category tabs."},
    {"showGroupTabCounts", "Shows item counts on supported group tabs."},
    {"popupHoverOpen", "After popupHoverDelayMs, hovering over a Dock folder or native popup widget, a desktop collection expand button, or a single-cell Desktop Files, File Group, Folder Mapping, Collection or Collection Group widget opens its popup. Does not launch individual files or enable tab switching."},
    {"popupHoverDelayMs", "Sets in milliseconds how long a supported opener must be hovered before auto-opening the popup."},
    {"popupCloseOnMouseLeave", "Closes applicable popups when the pointer leaves the popup and its applicable opener region."},
    {"backgroundPreset", "Selects the surface material preset. 0 is dark, 1 light, 6 dark glass, 7 light glass, 9 custom, 10 dark acrylic, 11 light acrylic, 12 taskbar transparent, and 13 transparent glass. Individual surfaces support different choices. Dark acrylic draws a neutral #2C2C2C tint at about 79 percent opacity. Light acrylic draws a neutral #FCFCFC tint at about 87 percent opacity. Both tints are drawn over a blurred backdrop."},
    {"cornerRadius", "Sets host panel corner curvature in logical units before per-surface scaling and geometry clamps."},
    {"contextMenuStyle", "Selects the Windows menu appearance. 0 is opaque Win11 following system light or dark, 1 and 2 are Win11 light and dark acrylic, 3 and 4 are opaque Win11 light and dark, 5 and 6 are Win10 light and dark, 7 is Win11 acrylic following the system theme, and 8 is Win10 following the system theme. The acrylic styles draw a light panel tint of about 15 percent opacity or a dark panel tint of about 17 percent over the backdrop."},
    {"glassEnabled", "Requests the glass material in the custom surface appearance. The active preset and host support determine the actual rendering."},
    {"glassBlurRadius", "Sets the blur radius for the glass material when the surface uses it."},
    {"acrylicEnabled", "Requests acrylic in the custom surface appearance. The resolved material and surface support determine whether acrylic is used."},
    {"contentTheme", "Selects foreground colors separately from material. 0 is dark foreground theme mode and 1 is light foreground theme mode."},
    {"panelGradient", "Specifies custom background paint stops, angle and interval where the surface supports custom gradients."},
    {"groupTabHoverSwitch", "Changes the selected group child when its tab is hovered long enough. tabHoverDelayMs supplies the delay."},
    {"categoryTabHoverSwitch", "Changes the active file category when its tab is hovered long enough. tabHoverDelayMs supplies the delay."},
    {"tabHoverDelayMs", "Sets the hover delay in milliseconds for both enabled group and category tab hover switching."},
    {"windowPinBorderEnabled", "Shows the outline around a pinned topmost window."},
    {"windowPinBorderR", "Sets the enabled topmost window outline's red channel from 0 to 1."},
    {"windowPinBorderG", "Sets the enabled topmost window outline's green channel from 0 to 1."},
    {"windowPinBorderB", "Sets the enabled topmost window outline's blue channel from 0 to 1."},
    {"windowPinBorderWidth", "Sets the thickness of the enabled topmost window outline."},
    {"windowPinBorderOpacity", "Sets the opacity of the enabled topmost window outline from 0 to 1."},
    {"folderDoubleClickPreview", "Opens the SnowDesktop folder preview on supported folder double-clicks. Folder handling depends on the active native gesture path."},
});

template<>
inline constexpr auto Fields<snowdesktop::SurfaceTheme> = std::to_array<Description>({
    {"mode", "Selects the surface resolver mode. -1 follows the global binding and 4 applies independent appearance. The status bar also accepts dedicated glass modes, including 9 for transparent glass, and 7 and 8 for transparent backgrounds without glass blur. Use the target's surface-specific options."},
    {"customized", "Records whether this surface has its own appearance settings for the resolver."},
    {"appearance", "Stores independent material values used when the surface mode selects them."},
});

template<>
inline constexpr auto Fields<PopupAppearanceRule> = std::to_array<Description>({
    {"enabled", "Applies this surface override when on. Turning it off returns to the appearance inherited by that surface."},
    {"theme", "Defines the resolved appearance used by the enabled override."},
});

template<>
inline constexpr auto Fields<BarMonitorTheme> = std::to_array<Description>({
    {"preset", "Selects the screen theme. -2 uses this screen's default and applies only to window scenes. -1 follows the global theme. 0 and 1 select dark and light, 6 and 7 dark and light glass, 9 custom, and 10 and 11 dark and light acrylic. 13 selects transparent glass. The standalone status bar also supports 14 and 15 for a transparent background with dark or light text."},
    {"appearance", "Defines the material and text for custom preset 9. Dock corner radius follows the existing Dock corner-radius setting."},
});

template<>
inline constexpr auto Fields<BarMonitorThemes> = std::to_array<Description>({
    {"defaultTheme", "Applies when no window scene matches, or when the matching screen scene explicitly uses this screen's default. Null follows the first screen's default."},
    {"appWindow", "Applies while an app window is visible on this screen. Null inherits whether the first screen's app-window rule is enabled and which theme it uses."},
    {"maximizedWindow", "Applies ahead of the app-window rule while this screen has a maximized or fullscreen app window. Null inherits the first screen's maximized-window rule."},
});

template<>
inline constexpr auto Fields<StatusBarAppearanceRule> = std::to_array<Description>({
    {"enabled", "Applies the configured status bar appearance when the corresponding window state is active."},
    {"theme", "Defines the material and foreground theme for this window-state override."},
});

template<>
inline constexpr auto Fields<PanelGradient> = std::to_array<Description>({
    {"enabled", "Uses the custom gradient where the selected surface material supports it."},
    {"angle", "Rotates the gradient axis in degrees across the surface."},
    {"start", "Sets the normalized start of the gradient interval along its axis and must precede end."},
    {"end", "Sets the normalized end of the gradient interval along its axis and must follow start."},
    {"stops", "Supplies the ordered color and opacity stops used to paint that interval. The native validator requires distinct valid positions."},
});

template<>
inline constexpr auto Fields<PanelGradientStop> = std::to_array<Description>({
    {"position", "Sets the stop position from 0 to 1 within the gradient interval."},
    {"color", "Sets the stop's packed RGB color as an integer."},
    {"opacity", "Sets the alpha of this stop from 0 transparent to 1 opaque."},
});

template<>
inline constexpr auto Fields<CategorySettings> = std::to_array<Description>({
    {"tabFontSize", "Sets the nominal font size for file category tabs before the host scales their layout."},
    {"rules", "Edits the category labels and extension match rules used to classify desktop items. .URL:STEAM and .URL:EPIC match their respective game launch shortcuts. Applying changes can move items between categories or affect automatic collection."},
    {"collectProgramsEnabled", "Includes eligible program shortcuts in category collection. Their eligibility still depends on classification and the target component's collection rules."},
});

template<>
inline constexpr auto Fields<CategoryRule> = std::to_array<Description>({
    {"id", "Identifies this category in tabs and collection ownership preferences. Keep existing IDs when changing a rule."},
    {"customLabel", "Overrides the name shown on the category tab."},
    {"extensions", "Sets the file extensions matched by this category rule."},
    {"enabled", "Includes this rule when classifying items and determining applicable collection sources."},
});


template<>
inline constexpr auto Fields<DockSettings> = std::to_array<Description>({
    {"position", "Selects the Dock edge. 0 is bottom, 1 top, 2 left, and 3 right. Desktop style and merged status bar constraints can change which positions are applicable."},
    {"edgeAttached", "Attaches the Dock to its monitor edge. Island distance and island backdrop settings apply to the detached presentation."},
    {"edgeDistanceScale", "Multiplies the detached Dock's nominal margin from the edge. It uses the desktop component margin as a baseline."},
    {"floatingShortcutMode", "Enables the floating Dock hotkey. Edge swipe is controlled separately by floatingEdgeSwipeEnabled."},
    {"floatingHotkeyModifiers", "Sets the Windows modifier mask for summoning the floating Dock."},
    {"floatingHotkeyVirtualKey", "Sets the Windows virtual key for summoning the floating Dock."},
    {"floatingEdgeSwipeEnabled", "Enables gesture-based invocation of the floating Dock subject to the fullscreen and monitor rules."},
    {"summonOnAppMinimize", "Allows minimization of an individual application window to summon the Dock. Show Desktop uses the Dock's current visibility and layer."},
    {"edgeRevealGesture", "Selects the reveal trigger at the eligible screen edge. 0 uses swipe and 1 uses hover."},
    {"edgeHoverDelayMs", "Sets the dwell time in milliseconds for the hover reveal gesture."},
    {"fullscreenPolicy", "Controls Dock behavior in fullscreen. 0 permits it, 1 blocks gesture invocation, and 2 applies full protection. Per-executable exceptions can override it."},
    {"fullscreenExceptions", "Overrides Dock fullscreen protection for individual executables."},
    {"maximizedAppExceptions", "Up to 128 unique absolute .exe paths, case insensitive. Settings shows this shared list when any visible standalone Dock has reserveScreenSpace enabled and showOnlyWhenSummoned off after monitor overrides. On each such display, a listed frontmost maximized app temporarily releases the Dock's Shell reservation. Edge reveal remains available. Other modes retain the list without applying it."},
    {"monitorScope", "Selects a display preset. 0 is the first monitor, 1 the last, and 2 all eligible monitors. Writing this field clears the explicit monitorVisibility selection and leaves general.dockEnabled as set."},
    {"monitorVisibility", "Saved selection of monitor roles. Add 1 for first, 2 for last and 4 for other monitors. A single monitor is both first and last. -1 follows monitorScope, and 0 selects no monitors. general.dockEnabled governs whether Dock is active."},
    {"showWindowsButton", "Shows the Windows or Start button in the Dock."},
    {"showQuickSearchButton", "Shows the Quick Navigation button in the Dock."},
    {"startIconBorder", "Adds a border and insets the default Dock Start icon while icon beautification is off for it. Turn off to draw the default icon at the full Dock icon size. Defaults to on."},
    {"quickSearchIconBorder", "Adds a border and insets the default Dock Quick Search icon while icon beautification is off for it. Turn off to draw the default icon at the full Dock icon size. Defaults to on."},
    {"recycleBinIconBorder", "Adds a border and insets the default Dock Recycle Bin icon while icon beautification is off for the current state. Turn off to draw the default icon at the full Dock icon size. The empty and full states share this preference. Defaults to on."},
    {"showRunningApps", "Reports the running-app display state. The current product keeps it enabled."},
    {"showWindowPreviews", "Opens a larger preview of an application's windows when hovering over its Dock icon or title capsule, or swiping from the icon toward the screen content. Moving beyond the hover tolerance within a title capsule restarts the delay before its preview opens. Clicking an icon with multiple windows opens the picker even when this setting is off."},
    {"minimizeWindowsIntoApplicationIcon", "On groups minimized windows under their application icons. Off keeps the application icons and shows a separate thumbnail for each eligible minimized window in the Dock task area. The thumbnails anchor minimize and restore animations. Primary-click restores the window, and middle-click requests that window to close. Drag a thumbnail for an unpinned app to a Dock insertion point to pin the app. The thumbnail remains associated with its window. An encrypted cache can reuse the last available image for the same window if SnowDesktop restarts within the same Windows session. The showWindowPreviews setting controls larger previews from the application icons independently."},
    {"singleClickLaunchItems", "Enables launching ordinary Dock items with a single click."},
    {"freeItemOrder", "Lets entries move between the pinned and file sections. Quick Search is sortable within the file section, including relative to Recycle Bin and separators. Off returns ordinary entries to their default sections, keeps separators in their current sections, and places Quick Search followed by Recycle Bin at the end of the file section. Recycle Bin can still be dragged to the desktop. While dragging Recycle Bin over the Dock, press Space to preview free item order and drop it to apply the setting. The grouped order becomes the current layout and is used when free item order is turned on again. When the file section exceeds 40 percent of a Dock's available length, its items join the shared application scroll track."},
    {"startMenuKeepTaskbarHidden", "Keeps an auto-hidden or always-hidden Windows taskbar hidden while opening Start from an active persistent Dock. Requires Start menu and taskbar integration. Defaults to on for a new profile and also enables the Windows-key option to take effect."},
    {"startMenuKeepTaskbarHiddenOnWinKey", "Keeps an auto-hidden or always-hidden Windows taskbar hidden when the Windows key opens Start. Requires Start menu and taskbar integration, an enabled Dock with its Start button visible, and startMenuKeepTaskbarHidden. Desktop passthrough bypasses this behavior. Defaults to on for a new profile."},
    {"showFrequentItems", "Displays frequently used items along with the Dock's other entries. frequentItemCount limits their count. Dragging a frequent item to a Dock insertion point moves the desktop entry into the Dock. Hold Ctrl while dropping to keep the desktop entry and create a Dock mapping."},
    {"keepWhenDesktopHidden", "Keeps the Dock eligible when SnowDesktop hides desktop items."},
    {"allowDesktopContentOverlap", "Allows desktop content, including native desktop widgets, to overlap the Dock. When false, a persistent Dock reserves desktop space even if maximized windows do not avoid it. Shell work area limits still apply."},
    {"showOnlyWhenSummoned", "Keeps the Dock hidden until summoned. On a touchscreen, swipe inward from its edge; Windows can reserve its own system edge gestures."},
    {"reserveScreenSpace", "Reserves space for the standalone persistent Dock unless a maximizedAppExceptions rule matches. Reserved Docks skip occlusion-based slides. When off, all maximized apps can cover the Dock. Desktop overlap is controlled separately. Fullscreen protection still applies."},
    {"lastMonitorUseHomeSize", "Uses the home Dock sizing on the last monitor instead of deriving sizes independently for that monitor."},
    {"mergedBarHeight", "Sets the merged Dock and status bar height independently of page density and merged icon scaling."},
    {"frequentItemCount", "Limits how many frequent items can appear when that Dock section is enabled."},
    {"thicknessScale", "Scales the ordinary Dock's thickness and associated layout sizing. The merged bar uses its own height."},
    {"mergedIconScale", "Scales the icon within the merged bar without changing its height."},
    {"systemTaskbarAutoHide", "Enables Windows auto-hide globally in all three hidden modes. SnowDesktop tries up to four times per loss and can retry after a settled monitor change or Explorer restart. Repairs during display or Shell recovery are silent. The Windows setting persists after exit. Set both this and suppressSystemTaskbar to false to select Always visible. This requests auto-hide off once, with up to four attempts within 20 seconds and a warning if unconfirmed. Shell support and taskbar position affect availability."},
    {"suppressSystemTaskbar", "Forces systemTaskbarAutoHide on and additionally hides the taskbar on Dock displays while the Dock is enabled, or on every display when suppressSystemTaskbarAllMonitors is true. System panels can reveal it temporarily. Turning suppression off alone leaves Windows auto-hide enabled."},
    {"suppressSystemTaskbarAllMonitors", "When suppression is enabled, extends the additional hiding to all displays, even without a Dock. Windows auto-hide itself always applies globally."},
    {"systemTaskbarAlignment", "Requests left alignment with 0 or centered alignment with 1. The Windows shell applies the request asynchronously."},
    {"systemTaskbarBackdropEnabled", "Enables SnowDesktop's backdrop treatment for the Windows taskbar. Availability depends on shell support and runtime modules."},
    {"systemTaskbarFollowPersonalization", "Inherits the global personalization for the taskbar backdrop instead of using independent appearance."},
    {"systemTaskbarContentTheme", "Sets taskbar foreground colors. -1 inherits, 0 selects light and 1 selects dark."},
    {"systemTaskbarAppearance", "Stores independent base taskbar material when appearance following is off."},
    {"systemTaskbarVisibleWindow", "Overrides taskbar appearance when an applicable window is visible."},
    {"systemTaskbarMaximizedWindow", "Overrides taskbar appearance for the maximized-window scene."},
    {"systemTaskbarShellUi", "Overrides taskbar appearance while eligible Windows shell UI is active."},
    {"hoverEffect", "Selects the Dock icon hover effect. 0 is off. In mode 1, a titled item magnifies when the pointer is over its icon. Mode 2 moves a wave of icon heights along the Dock, including the fixed controls beside a scrolling lane. A titled item peaks over its icon and retains some magnification over its text. Title text keeps its normal size. The active animation policy controls whether the effect runs."},
    {"hoverScale", "Sets the maximum icon scale for the Dock hover wave, from 1 through 2. The actual scale depends on the available space and the widths of nearby items."},
    {"launchEffect", "Selects the animation for a Dock entry when launched. The active animation policy can suppress it."},
    {"windowEffect", "Selects the Dock-integrated window minimize and restore effect. 0 uses Windows' current animation settings, including for the SnowDesktop Settings window. The destination Dock's monitor override takes precedence. Win+M uses this minimize effect for eligible windows when the Explorer hotkey integration is available. Show Desktop can use its separate screen-edge effect regardless of this value. 3 is the macOS-style Genie effect, which falls back to Scale when Genie cannot run. Availability depends on the window and current animation policy."},
    {"followComponentAppearance", "Inherits shared component appearance for the Dock. Independent Dock appearance uses its own preset and custom values."},
    {"customAppearance", "Stores independent Dock material used by the custom preset."},
    {"appearancePreset", "Selects the Dock material preset when independent appearance is active."},
    {"classicTaskbarSystemTheme", "Sets the shared Windows 10 shell theme for taskbar and panels. -1 matches appearance, 0 is light and 1 is dark."},
    {"trayApplications", "Configures executable-specific rules for using eligible application tray actions from direct Dock items and from apps opened within Dock collections and collection groups. Multiple matching tray icons appear in a menu with an option to start a new process."},
    {"followComponentCornerRadius", "Uses the component corner radius for the Dock instead of the independent Dock radius."},
    {"cornerRadius", "Sets the independent Dock corner radius when it does not follow the component radius."},
    {"attentionDotSizeScale", "Scales the visual size of the running or attention marker independently of the Dock icon."},
    {"attentionDotOffset", "Shifts the indicator relative to the icon in units scaled by its layout."},
    {"blurReservedSpace", "Adds the reserved strip's backdrop for a detached, persistent Dock that reserves work area."},
    {"maximizedWindow", "Defines the Dock appearance override for a maximized application window."},
    {"appWindow", "Defines the Dock appearance override for the normal application-window scene."},
    {"edgeCentered", "When edgeAttached is enabled, groups Dock contents at the center while the background spans the screen edge. False spreads the contents across the same edge."},
    {"singleIsland", "When edgeAttached is false, true places both Dock widget regions inside the main island and centers the whole group. False uses separate side islands and is the default. This preference has no effect while the Dock is edge-attached or merged."},
    {"showWindowTitles", "Shows one title per eligible window or recognized taskbar document beside its application icon on Docks with a running area. With free arrangement, this also applies to running applications placed in the Files area. Long titles fade at the clipped edge and loop while hovered. Clicking selects the window or document and can restore or minimize its application window. Capsule titles replace the floating text tooltip. Hovering shows the shared thumbnail preview when window previews are enabled."},
    {"windowTitlesOnlyMultiple", "Limits Dock titles to applications with at least two eligible windows or taskbar documents when showWindowTitles is enabled. New settings default to true. False shows titles for single-window applications as well. The choice is saved even while titles are off and applies to every Dock with a running area."},
    {"lastMonitorOverride", "Overrides selected Dock fields for the last monitor in SnowDesktop's monitor order. Null fields follow the first monitor's settings. Editing requires Advanced Features."},
    {"otherMonitorOverride", "Overrides selected Dock fields for every monitor between the first and the last. Null fields follow the first monitor's settings. Editing requires Advanced Features."},
    {"lastMonitorThemes", "Overrides the default and two window-scene themes for the last screen. A status bar merged with the Dock on this screen shares its appearance. Adding overrides requires Advanced Features."},
    {"otherMonitorThemes", "Overrides the default and two window-scene themes for screens between the first and last. Each screen matches window scenes independently. Adding overrides requires Advanced Features."},
    {"runningAreaCurrentMonitorOnly", "Filters the running area of every Dock by the monitor containing each window. False lists windows from all monitors. True lists windows from the Dock's own monitor and routes windows from monitors without a running area to the primary monitor's Dock when available. Per-monitor showRunningArea overrides still control whether an area is visible. Fixed launchers keep their normal behavior."},
    {"mergedCenterWidthScalePercent", "Scales the central Dock content's maximum width from 50 to 200 percent of the automatic width on each monitor where the bars are merged. 100 preserves automatic sizing based on width and DPI. The center uses up to 80 percent of the full bar so room remains on both sides."},
});

template<>
inline constexpr auto Fields<DockMonitorOverride> = std::to_array<Description>({
    {"position", "Places this role's Dock on the bottom, top, left or right using values 0 through 3. Null inherits the first monitor."},
    {"edgeAttached", "Selects an edge-attached Dock when true or an island when false. Null inherits the first monitor."},
    {"edgeCentered", "Centers the contents of an edge-attached Dock while retaining the full edge background. False spreads the contents along the edge. Null inherits the first monitor."},
    {"singleIsland", "Selects one centered island containing the Dock and both widget regions when true. False uses separate widget islands. Null inherits the first monitor. Applies only to an island Dock."},
    {"thicknessScale", "Scales the standalone Dock on this role from 0.5 through 2. Null inherits the first monitor."},
    {"showOnlyWhenSummoned", "Hides the Dock until invoked on this role. Its standalone Dock reserves no work area while using this setting. Null inherits the first monitor."},
    {"allowDesktopContentOverlap", "Allows desktop content including native widgets to overlap this role’s Dock. When false, desktop content avoids a persistent Dock independently of the maximized-window reservation. Null inherits the first monitor."},
    {"reserveScreenSpace", "Reserves work area for this role's standalone persistent Dock except for maximizedAppExceptions. Reserved Docks skip occlusion-based slides. Fullscreen protection still applies. Null inherits the first monitor."},
    {"showFrequentItems", "Shows the Dock entries for frequently used items on this role. Null inherits the first monitor."},
    {"keepWhenDesktopHidden", "Keeps this role's Dock visible when SnowDesktop hides desktop items. Null inherits the first monitor."},
    {"showRunningArea", "Shows running application entries, their window titles and separate minimized thumbnails on this role. False keeps the Dock's launcher entries. Null follows the first monitor, where the running area is always enabled."},
    {"hoverEffect", "Chooses the Dock hover effect for this role. 0 is off. In mode 1, a titled item magnifies when the pointer is over its icon. Mode 2 moves a wave of icon heights along the Dock, including the fixed controls beside a scrolling lane. A titled item peaks over its icon and retains some magnification over its text. Title text keeps its normal size. The active animation policy controls whether the effect runs. Null inherits the first monitor."},
    {"hoverScale", "Sets the maximum icon scale for the Dock hover wave, from 1 through 2. The actual scale depends on the available space and the widths of nearby items. Null inherits the first monitor."},
    {"launchEffect", "Selects the application launch effect displayed on this role's Dock. 0 is off, 1 is bounce, and 2 is gentle scale. Null inherits the first monitor."},
    {"windowEffect", "Selects this Dock's minimize and restore animation when it is the animation destination. The supported values match dock.windowEffect. Null inherits the first monitor. Runtime animation policy and window support determine availability."},
});

template<>
inline constexpr auto Fields<DockAppearanceRule> = std::to_array<Description>({
    {"enabled", "Enables this Dock appearance override for the corresponding window scene."},
    {"appearancePreset", "Selects the Dock material for the scene. -1 uses the shared theme and the custom preset uses appearance."},
    {"appearance", "Stores the independent surface material used for this scene's custom appearance."},
});

template<>
inline constexpr auto Fields<SystemTaskbarDynamicRule> = std::to_array<Description>({
    {"enabled", "Enables the taskbar backdrop override for this window or shell scene."},
    {"themeMode", "Selects this scene's material. 0 native, 1 global, 2 dark, 3 light, 4 dark glass, 5 light glass, 6 dark acrylic, 7 light acrylic, 8 custom, 9 transparent without blur, and 10 transparent glass."},
    {"contentTheme", "Sets the foreground contrast for this override. -1 leaves the preset's foreground theme in effect."},
    {"appearance", "Supplies independent material values when this rule selects the custom theme."},
});

template<>
inline constexpr auto Fields<DockFullscreenException> = std::to_array<Description>({
    {"executable", "Identifies the executable whose fullscreen protection this exception overrides."},
    {"policy", "Applies 0 allow, 1 block gestures or 2 full protection to a matching application."},
});

template<>
inline constexpr auto Fields<DockTrayRule> = std::to_array<Description>({
    {"executable", "Matches the tray-owning executable for a Dock tray action rule."},
    {"matchPath", "Matches the full executable path when enabled. Otherwise the filename is used."},
    {"enabled", "Activates this executable-specific Dock tray behavior."},
    {"doubleClick", "Uses the tray double-click action for this mapping instead of the ordinary tray click action."},
});

template<>
inline constexpr auto Fields<NavigationSettings> = std::to_array<Description>({
    {"enabled", "Enables the configured Quick Navigation keyboard shortcut."},
    {"modifiers", "Sets the Windows modifier mask for the Quick Navigation shortcut."},
    {"virtualKey", "Sets the Windows virtual key for the Quick Navigation shortcut."},
    {"desktopViewMode", "Selects how the Quick Navigation desktop tab presents entries. 0 is tiles, 1 source, 2 initials, and 3 frequency."},
    {"lastCollapsed", "Remembers the last collapsed state of the Quick Navigation interface."},
    {"layout", "Controls the Quick Navigation panel and result layout in logical units."},
    {"prefixes", "Sets the trigger tokens for application, file, web, settings, Run and calculator queries in that order."},
    {"defaultEngine", "Selects the default search engine by stable engine ID. The ID must exist in engines."},
    {"engines", "Defines the named web query engines, their prefixes and URL templates."},
    {"colors", "Overrides individual Quick Navigation color roles. Omitted roles follow the selected theme. Use #RRGGBB or #RRGGBBAA with alpha last."},
    {"mappingViewMode", "Selects presentation for mapped folders. 0 is tiles, 1 source order, and 2 initials."},
    {"widgetSortByInitial", "Stores per-component Quick Navigation alphabetical ordering using stable component IDs. Missing or false uses the original order."},
    {"appSuggestionsEnabled", "Shows eligible application suggestions in Quick Navigation."},
    {"favoritesEnabled", "Shows the favorites section in the expanded Quick Navigation desktop tab in every view mode when the search is empty. Drag an item onto another favorite to save a new order."},
    {"favorites", "Stores ordered Quick Navigation shortcuts to files, folders, desktop items and applications."},
});

template<>
inline constexpr auto Fields<QuickNavigationLayout> = std::to_array<Description>({
    {"expandedWidth", "Sets the preferred panel width in expanded Quick Navigation mode before window constraints."},
    {"collapsedWidth", "Sets the preferred panel width in collapsed Quick Navigation mode before window constraints."},
    {"maximumHeight", "Caps the Quick Navigation panel height. The monitor work area can impose a smaller cap."},
    {"visibleRows", "Limits the number of visible content rows before scrolling."},
    {"padding", "Sets inset between the Quick Navigation panel edge and its content."},
    {"searchHeight", "Sets the height of the search input area."},
    {"iconSize", "Sets the preferred Quick Navigation tile icon size independently of ordinary desktop icon size."},
    {"gridGap", "Sets spacing between Quick Navigation tile columns."},
    {"rowGap", "Sets spacing between applicable Quick Navigation rows."},
    {"fontSize", "Sets the primary result label font size."},
    {"secondaryFontSize", "Sets the metadata or secondary result text size."},
    {"searchFontSize", "Sets the Quick Navigation search input font size."},
    {"resultRowHeight", "Sets the preferred height of a search result row before layout constraints."},
    {"labelLines", "Sets how many lines Quick Navigation tile labels may use."},
    {"cornerRadius", "Sets the main panel corner radius."},
    {"searchRadius", "Sets the search field corner radius."},
    {"tabRadius", "Sets the radius of the tab background."},
    {"itemRadius", "Sets the selectable result or tile background corner radius."},
});

template<>
inline constexpr auto Fields<QuickNavigationSearchEngine> = std::to_array<Description>({
    {"id", "Stable engine identifier referenced by defaultEngine."},
    {"name", "Label shown for this search engine in the UI."},
    {"prefix", "Token that selects the engine in the Quick Navigation search input."},
    {"url", "Search URL template. The query substitution marker is {query}."},
});

template<>
inline constexpr auto Fields<QuickNavigationFavorite> = std::to_array<Description>({
    {"type", "Determines whether the favorite opens a file, folder, desktop item, or application."},
    {"target", "Stores the path or parsing name according to the favorite type."},
    {"desktopKey", "Preserves the stable layout identity for a favorite created from a desktop item."},
    {"name", "Sets the label shown for this favorite."},
});

template<>
inline constexpr auto Fields<app_fonts::Selection> = std::to_array<Description>({
    {"package", "Chooses the installed or imported font package. Read fonts for available selections. The font takes effect after restart."},
    {"family", "Chooses a family within the font package. The font takes effect after restart."},
});

template<>
inline constexpr auto Fields<calendar::DisplayPreferences> = std::to_array<Description>({
    {"enabled", "Enables alternate calendar display in supported calendar surfaces."},
    {"calendar", "Selects the calendar system by its advertised ID."},
    {"holidaysEnabled", "Retired display preference retained for saved-data compatibility."},
    {"region", "Retired display preference retained for saved-data compatibility."},
});


template<>
inline constexpr auto Fields<TrayPanelSettings> = std::to_array<Description>({
    {"id", "Identifies the additional tray panel across settings updates."},
    {"horizontalScroll", "Shows this panel as one horizontally scrolling row. When disabled, icons wrap in a tiled grid."},
    {"items", "Associates persistent tray IDs with this panel. The first group claiming an ID wins unless it is pinned to the bar. Use trayOrder to order the icons."},
});

template<>
inline constexpr auto Fields<StatusBarItemMonitorVisibility> = std::to_array<Description>({
    {"menu", "Selects the monitor roles for the system menu button."},
    {"cpu", "Selects the monitor roles for the CPU readout."},
    {"memory", "Selects the monitor roles for the memory and VRAM readout."},
    {"gpu", "Selects the monitor roles for the GPU readout."},
    {"processorPower", "Selects the monitor roles for the processor power readout."},
    {"traffic", "Selects the monitor roles for the network traffic readout."},
    {"diskIo", "Selects the monitor roles for the disk read and write readout."},
    {"tray", "Selects the monitor roles for the whole tray, including its icons and overflow button."},
    {"controlCenter", "Selects the monitor roles for the control-center entry, its system indicators, the input method indicator and the keyboard layout button. Their individual visibility settings still apply."},
    {"clock", "Selects the monitor roles on which the date and time appear in the status bar."},
    {"notifications", "Selects the monitor roles on which the notification center button appears."},
    {"quickSearch", "Selects the monitor roles for the status-bar Quick Search button."},
    {"taskView", "Selects the monitor roles for the Task View button."},
    {"foregroundAppName", "Selects the monitor roles for the foreground application name in either the leading or centered position."},
    {"showDesktop", "Selects the monitor roles with a clickable Show Desktop target at the right edge of the status bar. The Show Desktop setting still controls whether the target is enabled. Windows keeps its own Win+D shortcut."},
});

template<>
inline constexpr auto Fields<StatusBarSettings> = std::to_array<Description>({
    {"enabled", "Shows the SnowDesktop status bar on the selected monitors. Clearing all display-scope checkboxes turns it off. Turning it back on with this switch restores the saved selection. It merges with Dock where both bars use the same attached edge."},
    {"position", "Places the standalone status bar at the bottom with 0 or top with 1. Merged positioning follows the combined bar. Built-in status bar panels open inward from the effective edge on their source monitor."},
    {"monitorScope", "Selects a display preset. 0 is the first monitor, 1 the last, and 2 all eligible monitors. Writing this field clears the explicit monitorVisibility selection and leaves enabled as set."},
    {"monitorVisibility", "Saved selection of monitor roles. Add 1 for first, 2 for last and 4 for other monitors. A single monitor is both first and last. -1 follows monitorScope, and 0 selects no monitors. enabled governs whether the status bar is active."},
    {"scale", "Scales the standalone status bar and newly opened built-in status bar panels on the source monitor. Panels shrink further if needed to fit its work area. The merged bar height comes from dock.mergedBarHeight."},
    {"theme", "Selects the base status bar appearance when no enabled scene override applies."},
    {"clock", "Shows the status bar clock and its click target."},
    {"tray", "Enables the status bar tray presentation. Which icons can be pinned depends on the tray runtime and visible shell entries."},
    {"network", "Includes the network indicator in the control-center display."},
    {"volume", "Includes the volume indicator in the control-center display."},
    {"battery", "Includes the battery indicator when battery information is available."},
    {"controlCenter", "Shows the control-center entry point and its configured indicators."},
    {"cpu", "Shows CPU utilization and temperature in the status bar. Missing telemetry appears as a dash. General settings can authorize a separate elevated temperature helper. Some CPUs also require PawnIO. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"memory", "Shows physical memory and the selected adapter's dedicated graphics memory utilization. Clicking opens the combined memory panel. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"gpu", "Shows utilization and temperature for the selected GPU in the status bar. Automatic selection prefers the adapter with the most dedicated memory. If Windows has no reading, a separate sensor process can supply it. General settings control its elevation independently of window interaction support. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"traffic", "Displays sampled download and upload rates when available. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"audioControls", "Includes audio controls in the built-in control-center panel."},
    {"brightnessControls", "Includes supported display brightness controls in the built-in control-center panel."},
    {"wifiControls", "Includes Wi-Fi controls in the built-in control-center panel."},
    {"bluetoothControls", "Includes Bluetooth controls in the built-in control-center panel."},
    {"mediaControls", "Includes media session controls in the built-in control-center panel."},
    {"powerControls", "Includes power controls in the built-in control-center panel."},
    {"pinnedTrayItems", "Selects eligible tray entries by persistent ID for direct display."},
    {"trayOrder", "Orders known tray entries by persistent ID."},
    {"menu", "Shows the system menu button."},
    {"quickSearch", "Shows the Quick Navigation button."},
    {"taskView", "Shows a button that opens Windows Task View."},
    {"clockSystemPanel", "Uses the Windows panel for the clock click behavior instead of the built-in calendar panel."},
    {"controlCenterSystemPanel", "Uses the Windows panel for the control-center click behavior instead of the built-in panel."},
    {"inputMethodSystemPanel", "Uses the Windows panel for the input-method click behavior."},
    {"leftOrder", "Orders the leading quick-action buttons and leading Lua status-bar icons in one sequence. Use menu, quickSearch, taskView or widget: followed by the UTF-8 widget instance identifier. Unlisted leading icons keep their placement order after the configured sequence. Each item's own visibility and display scope still apply."},
    {"rightOrder", "Stores the configured ordering for trailing status bar items."},
    {"legacyShellUi", "Retired scene retained to round-trip existing saved settings."},
    {"maximizedWindow", "Overrides the bar's appearance for an eligible maximized window when enabled."},
    {"legacyVisibleWindow", "Retired scene retained to round-trip existing saved settings."},
    {"noWindow", "Retired scene retained to round-trip existing saved settings."},
    {"inputMethod", "Shows the input method indicator when available."},
    {"quickControlOrder", "Selects and orders quick controls by identifier. Omitted controls stay hidden."},
    {"hiddenQuickControls", "Stores quick control IDs explicitly hidden from the panel."},
    {"clockShowSeconds", "Includes seconds in the clock text when the clock is shown."},
    {"timeNotificationRightAligned", "Aligns time and notifications to the right in the standalone bar. Merged layout and centered app names can force right alignment."},
    {"batteryPercentage", "Adds battery percentage text to the control-center indicator when valid battery data is present."},
    {"showDesktop", "Shows the desktop control for the status bar."},
    {"controlCenterSingleIcon", "Uses one control-center glyph instead of the group of indicators where applicable."},
    {"notifications", "Shows the notification entry and uses the available quiet or pending state for its glyph."},
    {"reserveScreenSpace", "Defaults to true. Reserves screen space for the standalone status bar except for summonOnlyWhenMaximizedApps. When off, all apps may cover the bar and the screen edge can bring it forward. The desktop grid stays clear. Summon-only mode and merged Dock policy take precedence."},
    {"summonOnlyWhenMaximizedApps", "Up to 128 unique absolute .exe paths, matched without regard to case. Settings shows this shared list when any visible standalone status bar has reserveScreenSpace enabled and showOnlyWhenSummoned off after monitor overrides. On each such display, a listed frontmost maximized app temporarily releases the bar's work area reservation. The bar stays behind apps until revealed from the edge. Other modes retain the list without applying it. Merged bars follow the Dock. An empty list disables this rule."},
    {"showOnlyWhenSummoned", "Keeps an eligible independent status bar hidden without reserving screen space. A touch swipe inward from its screen edge can reveal it. A merged bar follows the Dock."},
    {"edgeRevealGesture", "Chooses swipe with 0 or hover with 1 for an eligible independent status bar reveal."},
    {"foregroundAppName", "Displays the name of the active application when available."},
    {"foregroundAppNameCentered", "Centers the foreground application name on a standalone status bar, adjusting the clock and notification layout. Merged bars keep the name in the leading section."},
    {"appWindow", "Overrides the bar appearance for the eligible non-maximized application-window scene when enabled."},
    {"metricOrder", "Orders enabled information groups and mixed status-bar components in one shared row. The identifiers cpu, gpu, memory, processorPower, traffic and diskIo are reserved insertion points, not proof that a readout exists. A component uses bar-widget: followed by its UTF-8 instance identifier. Each item's monitor scope determines where it appears."},
    {"lastMonitorOverride", "Overrides selected status bar fields for the last monitor. Null fields follow the first monitor's settings. Editing requires Advanced Features."},
    {"otherMonitorOverride", "Overrides selected status bar fields for all monitors between the first and last. Null fields follow the first monitor's settings. Editing requires Advanced Features."},
    {"lastMonitorThemes", "Overrides the standalone status bar's default and window-scene themes for the last screen. A merged bar follows its screen's Dock theme. Adding overrides requires Advanced Features."},
    {"otherMonitorThemes", "Overrides the standalone status bar's default and window-scene themes for screens between the first and last. Each screen matches window scenes independently. Adding overrides requires Advanced Features."},
    {"trayHorizontalScroll", "Shows the default overflow panel as a single horizontally scrolling row when enabled, or as a tiled grid when disabled."},
    {"trayPanels", "Lists additional overflow panels in display order, starting at the status bar. Each entry has a unique integer id from 1 to 512, a horizontalScroll flag, and items containing persistent tray IDs. Pinned IDs stay on the status bar. Unassigned IDs appear in the default panel. Empty groups are removed, while an offline item's assignment is retained."},
    {"cpuTemperature", "Retained for old configurations. cpuReadoutMode controls temperature visibility for the CPU group."},
    {"cpuPower", "Legacy inline CPU power preference. Older saved layouts without processorPower use it during migration."},
    {"cpuFrequency", "Retained for old configurations. Frequency is now shown in the CPU detail panel."},
    {"gpuTemperature", "Retained for old configurations. gpuReadoutMode controls temperature visibility for the GPU group."},
    {"gpuPower", "Legacy inline GPU power preference. Older saved layouts without processorPower use it during migration."},
    {"gpuFrequency", "Retained for old configurations. Frequency is now shown in the GPU detail panel."},
    {"gpuAdapterId", "Stores the opaque adapter selected in the native GPU panel. An empty string restores automatic selection. If the saved adapter is missing, the bar uses an available adapter and retains the preference."},
    {"cpuReadoutMode", "Controls the enabled CPU group. 0 stacks both readings in tall bars and otherwise alternates every three seconds. 1 shows both on one line. 2 always alternates. 3 shows utilization only and 4 shows temperature only. Single-reading modes show a dash when the selected reading is unavailable. Monitor role overrides take precedence."},
    {"memoryReadoutMode", "Controls the enabled memory group. 0 stacks both readings in tall bars and otherwise alternates every three seconds. 1 shows both on one line. 2 always alternates. 3 shows RAM only and 4 shows dedicated VRAM only. Single-reading modes show a dash when the selected reading is unavailable. Monitor role overrides take precedence."},
    {"gpuReadoutMode", "Controls the enabled GPU group. 0 stacks both readings in tall bars and otherwise alternates every three seconds. 1 shows both on one line. 2 always alternates. 3 shows utilization only and 4 shows temperature only. Single-reading modes show a dash when the selected reading is unavailable. Monitor role overrides take precedence."},
    {"trafficReadoutMode", "Chooses the network rate counter's presentation while it is shown. 0 shows download and upload on separate rows if the bar is tall enough and otherwise shows both on one line. 1 always displays both rates on one line. 2 alternates the rates every three seconds."},
    {"processorPower", "Shows CPU package and selected GPU power when supported. Clicking opens the combined power panel. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"diskIo", "Shows aggregate physical disk read and write throughput. Clicking opens the disk throughput panel. Reflects status-bar placements. Switching on adds a missing item. Switching off removes this metric from the status bar only, preserving modes and desktop and Dock placements."},
    {"processorPowerReadoutMode", "Controls the enabled power group. 0 stacks both readings in tall bars and otherwise alternates every three seconds. 1 shows both on one line. 2 always alternates. 3 shows CPU package watts only and 4 shows selected GPU watts only. Single-reading modes show a dash when the selected reading is unavailable. Monitor role overrides take precedence."},
    {"diskIoReadoutMode", "0 stacks read and write rates in tall bars and otherwise shows both on one line. 1 always shows both on one line. 2 alternates every three seconds."},
    {"itemMonitorVisibility", "Sets the display scope of individual status-bar items. For each item, add 1 for first, 2 for last and 4 for other monitors. The default is 7. A sole monitor is both first and last. If the selection has no status bar, the item temporarily appears on the first available status bar. The item's own visibility and the status bar enable setting still apply."},
    {"foregroundAppNameBefore", "Places the leading foreground application name before a neighboring item key. When that item is absent, foregroundAppNameAfter can restore the position. A leading icon uses widget: followed by its UTF-8 instance identifier, while a mixed readout widget uses bar-widget: followed by its identifier."},
    {"foregroundAppNameAfter", "Places the leading foreground application name after a neighboring item key when foregroundAppNameBefore is unavailable. Empty or unavailable anchors leave the name after the quick-action buttons. These anchors are saved while the name is centered."},
});

template<>
inline constexpr auto Fields<StatusBarMonitorOverride> = std::to_array<Description>({
    {"position", "Places this role's status bar at the bottom with 0 or at the top with 1 and makes its built-in panels open inward from that edge. An attached Dock on the same edge merges with it. Null inherits the first monitor."},
    {"scale", "Scales this role's standalone status bar and newly opened built-in status bar panels from 0.75 through 3. Panels can shrink to fit the work area. A merged bar uses the common merged height. Null inherits the first monitor."},
    {"showOnlyWhenSummoned", "Hides this role's standalone status bar until summoned. A merged status bar follows the Dock. Null inherits the first monitor."},
    {"reserveScreenSpace", "Reserves space for this role's standalone status bar except for listed maximized apps. Disabled by summon-only mode. A merged bar follows the Dock. Null inherits the first monitor."},
    {"edgeRevealGesture", "Chooses swipe with 0 or hover with 1 for the standalone status bar on this role. Null inherits the first monitor."},
    {"controlCenterSingleIcon", "Displays a single control-center icon when true and the group of indicators when false. Null inherits the first monitor. Global control-center visibility and the control center's item display scope still apply."},
    {"cpuReadoutMode", "Selects adaptive, single-line or alternating CPU readings with 0, 1 or 2, utilization only with 3, or temperature only with 4. Null inherits the first monitor. The group's visibility and monitor scope still apply."},
    {"memoryReadoutMode", "Selects adaptive, single-line or alternating memory readings with 0, 1 or 2, RAM only with 3, or dedicated VRAM only with 4. Null inherits the first monitor. The group's visibility and monitor scope still apply."},
    {"gpuReadoutMode", "Selects adaptive, single-line or alternating GPU readings with 0, 1 or 2, utilization only with 3, or temperature only with 4. Null inherits the first monitor. The group's visibility and monitor scope still apply."},
    {"trafficReadoutMode", "Selects adaptive, single-line or alternating download and upload rates with 0, 1 or 2. Null inherits the first monitor."},
    {"processorPowerReadoutMode", "Selects adaptive, single-line or alternating power readings with 0, 1 or 2, CPU package power only with 3, or selected GPU power only with 4. Null inherits the first monitor. The group's visibility and monitor scope still apply."},
    {"diskIoReadoutMode", "Selects adaptive, single-line or alternating disk read and write rates with 0, 1 or 2. Null inherits the first monitor."},
});

template<>
inline constexpr auto Fields<IconBeautifySettings> = std::to_array<Description>({
    {"enabled", "Enables the icon beautification pipeline for the applicable scope. Individual icon configuration can inherit or override the global setting."},
    {"preset", "Selects the icon treatment preset. 0 is none, 1 default beautify, 5 custom, 6 frosted glass, 7 dark frosted glass and 8 light frosted glass."},
    {"mode", "Selects subject treatment. 0 detects the icon structure, 1 adds a theme plate and shrinks the subject, and 2 adds a theme plate without shrinking for an individual icon."},
    {"backgroundOpacity", "Sets opacity of the generated background plate from 0 to 1."},
    {"glassEnabled", "Enables the glass treatment on the icon plate where the resolved preset uses it."},
    {"glassBlurRadius", "Sets the glass plate blur radius when that treatment is active."},
    {"edgeHighlightEnabled", "Enables the light reflection on the generated icon plate edge."},
    {"edgeHighlightWidth", "Sets the width of the enabled light reflection."},
    {"edgeHighlightStrength", "Sets the intensity of the enabled plate light reflection."},
    {"edgeLight", "Sets the directional lighting and glow on an enabled icon plate edge."},
    {"gradientEnabled", "Uses a gradient for the legacy icon plate colors. An enabled backgroundGradient supplies an explicit gradient."},
    {"gradientDirection", "Selects the axis of the legacy gradient. The explicit backgroundGradient supplies its own angle."},
    {"backgroundStartR", "Sets the red channel of the first legacy plate color."},
    {"backgroundStartG", "Sets the green channel of the first legacy plate color."},
    {"backgroundStartB", "Sets the blue channel of the first legacy plate color."},
    {"backgroundEndR", "Sets the red channel of the second legacy plate color when the legacy gradient is enabled."},
    {"backgroundEndG", "Sets the green channel of the second legacy plate color when the legacy gradient is enabled."},
    {"backgroundEndB", "Sets the blue channel of the second legacy plate color when the legacy gradient is enabled."},
    {"shape", "Selects the plate mask. 0 legacy rounded, 1 continuous rounded, 2 circle, 3 soft rounded and 10 pebble."},
    {"contentScale", "Sets the subject size relative to the plate when the mode scales the subject. It leaves the outer desktop icon size to desktop.itemIconSizeScale and the page metrics."},
    {"textureHighlightStrength", "Sets the strength of the texture highlight within the generated plate."},
    {"textureHighlightSize", "Sets the coverage of the generated texture highlight within the plate."},
    {"textureHighlightAngle", "Shifts the direction of the generated texture highlight."},
    {"textureShadeStrength", "Sets the strength of the generated plate shading."},
    {"textureEdgeHighlight", "Sets the texture's own edge highlight independently of the directional plate light."},
    {"filterEnabled", "Enables the color filter on the rendered icon subject."},
    {"filterStrength", "Sets how strongly the chosen color filter is blended into the subject."},
    {"filterTintR", "Sets the red channel of the subject filter tint."},
    {"filterTintG", "Sets the green channel of the subject filter tint."},
    {"filterTintB", "Sets the blue channel of the subject filter tint."},
    {"outlineEnabled", "Draws an independent outline around the generated icon plate."},
    {"outlineWidth", "Sets the enabled plate outline thickness."},
    {"outlineOpacity", "Sets alpha of the enabled plate outline from 0 to 1."},
    {"outlineR", "Sets the red channel of the enabled plate outline."},
    {"outlineG", "Sets the green channel of the enabled plate outline."},
    {"outlineB", "Sets the blue channel of the enabled plate outline."},
    {"shadowStrength", "Sets the shadow built into this icon treatment. Surface drop shadows are configured separately in desktop.iconShadows."},
    {"backgroundSource", "Selects the plate color source. 0 uses custom colors, 1 detects the original plate where possible, and 2 derives color from the icon accent."},
    {"backgroundGradient", "Supplies explicit plate color stops, opacity and angle when enabled."},
    {"filterMode", "Selects the subject color filter. 0 uses multiply, 1 preserves luminosity, and 2 maps luminosity to two tones."},
});

template<>
inline constexpr auto Fields<EdgeLightSettings> = std::to_array<Description>({
    {"direction", "Rotates the primary light direction around the surface edge."},
    {"spread", "Sets the angular span of the directional edge lighting."},
    {"feather", "Softens the boundary between directional edge light regions."},
    {"ambient", "Sets the base reflection contributed around the edge."},
    {"primary", "Sets strength of the main directional reflection."},
    {"opposite", "Sets strength of the reflection on the opposite side."},
    {"minimumWidth", "Sets the smallest relative edge-light band width."},
    {"widthVariation", "Controls how much the edge-light width varies around the contour."},
    {"innerGlow", "Sets the inner halo extent in the edge light."},
    {"outerGlow", "Sets the outer halo extent in the edge light."},
    {"glowStrength", "Sets how strongly the halo contributes to the edge light."},
    {"glowFalloff", "Controls attenuation of the edge-light halo."},
    {"glowThreshold", "Sets the threshold used to produce the halo."},
    {"shadowStrength", "Sets the shadow intensity around the highlighted edge."},
    {"shadowFalloff", "Controls attenuation of the edge shadow."},
});

template<>
inline constexpr auto Fields<runtime_modules::Policy> = std::to_array<Description>({
    {"allowed", "Specifies whether the taskbar, tray, window minimize, Start menu and wallpaper preview runtime modules are allowed, in that order. Disabling a module can disable dependent features. Fullscreen windows without the WS_MINIMIZEBOX style use native Windows minimize and restore even when the window minimize module is allowed."},
});

template<>
inline constexpr auto Fields<shell_extensions::Preferences> = std::to_array<Description>({
    {"enabled", "Legacy extension selector state preserved for compatibility. Active visibility comes from the scoped rules."},
    {"selections", "Legacy provider selections preserved for compatibility."},
    {"hidden", "Legacy hidden-item list preserved for compatibility."},
    {"shown", "Legacy shown-item list preserved for compatibility."},
    {"rulesVersion", "Version of the stored rule format."},
    {"rules", "Sets extension command visibility for object or background menus by stable command ID."},
    {"overrides", "Sets extension command visibility for specific invocation locations."},
    {"showAll", "Expands the commands of the current object or context and disables the granular visibility filtering while enabled."},
});

template<>
inline constexpr auto Fields<shell_extensions::Selection> = std::to_array<Description>({
    {"provider", "Legacy provider ID for this selection."},
    {"command", "Legacy command ID. Empty selects the provider group."},
    {"label", "Legacy display label for the selection. It is not used for command matching."},
    {"placement", "Legacy command placement in the menu."},
});

template<>
inline constexpr auto Fields<shell_extensions::HiddenItem> = std::to_array<Description>({
    {"id", "Legacy stable shell command ID."},
    {"context", "Legacy location of this entry."},
});

template<>
inline constexpr auto Fields<shell_extensions::Rule> = std::to_array<Description>({
    {"id", "Identifies the shell extension command to display or hide."},
    {"category", "Selects the object menu with 0 or the background menu with 1."},
    {"shown", "Selects whether the command is shown for the category."},
});

template<>
inline constexpr auto Fields<shell_extensions::LocationOverride> = std::to_array<Description>({
    {"id", "Identifies the shell extension command to override."},
    {"context", "Chooses the menu location for this override."},
    {"visibility", "Use 0 to inherit the broader rule, 1 to show, or 2 to hide the command."},
});
}
