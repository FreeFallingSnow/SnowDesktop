# Input, capture and rendering

With capability `navigationWindow:1`, read `app.getState.navigationWindow` for
the visible Quick Navigation host's screen-pixel `bounds` and Windows
`foreground` status. It is null when hidden or unavailable. Wait for
`navigationAnimating` and `navigationWindow.resizing` to clear. Compare the
host with `capture.monitors` and target the pane in `ui.snapshot` for input.
Private focus does not imply Windows foreground activation.

With capability `desktopPresentationState:1`, read `desktop.inspect` for
`items[].iconAvailable` (bitmap cached) and `iconLoading`. For a Windows desktop
widget, inspect `nativePresentation` on the owner. Compare `contentVisible`,
`contentId`, `occluded`, `showOnHoverOnly` and `dragging` before, during and
after moving or cancelling. An empty content ID indicates a suppressed drag
source. A transparent hover target can still accept input. Check
`app.getState.desktopContentMigration` for `running`, `storing`, `completed`,
`total` and `locationLocked`. Zero total while running means preparation.
Recheck file membership after the operation. Older hosts omit these fields.
With `nativeWidgetHoverState:1`, `nativePresentation.hovered` tracks pointer
presence on the native frame and `visibleHeight` reports its current panel
height in physical pixels, excluding the rim. Compare these with `contentVisible`
before entry, during expansion and after leaving. A selection, drag or open
popup can retain content after the pointer leaves.

With `softwareWidgetPresentation:1`, read `desktop.inspect` on the software
desktop and check the owner's `softwarePresentation`. For a widget with
`showOnHoverOnly`, compare `contentVisible` before, during and after hover.
A restored `inlineFolderPreview` can remain hidden. `hasComposition` may stay
true after exit because the host retains the hidden child. Check `occluded`
for full coverage and use capture to verify the final pixels on screen.

With `nativeWidgetOrder:1`, compare `desktop.inspect`'s `nativeWidgetOrder`
before and after Show Desktop on the Windows desktop. Check that `shown`
is positive and `sequence` advanced. The latest guard reports placement
`passes`, passes with outgoing images (`withAnimation`), checks waiting for
those images (`deferred`) and placement `failures`. After release expect
`protecting:false`, `topmost:0` and `unpaired:0`. A zero `withAnimation`
does not verify animation order. Check the actual transition visually too.

These extensions share the application control endpoint. Discover support using `api.describe` before using them.

## Private input

By default a thin border surrounds each screen during private input, even
with `showCursor:false`. Users can hide it in Settings > Agent Operations.
Check `input.state` to determine whether a session is active. SnowDesktop
ignores physical input on all displays until the session ends, whether or
not the border is visible. Always call `input.end` in a cleanup block.

1. Get an exact monitor ID and physical screen bounds from `capture.monitors`.
2. Start `input.begin {monitorId,x?,y?,showCursor?,crossMonitor?}` on the source monitor. Supply x and y together. Retain the returned `sessionId`. For a drag between monitors, check `api.describe.capabilities.crossMonitorPointer:1` and set `crossMonitor:true`. Keep one session through button release, sending moves only to physical points on the reported displays. Skip gaps between displays. If the display layout changes, refresh `capture.monitors` and begin again. Leave the option out for single-monitor input or older hosts.
3. Inspect `ui.snapshot` for currently visible native element bounds. Coordinates are physical screen pixels, including negative monitor origins. Refresh after layout, menu, popup or search changes. Wait for popup animations to settle before resolving targets.
4. Queue `input.pointer` events: `move` with integer x/y; `down` or `up` with `button:"left"|"right"|"middle"`; `wheel` with nonzero integer `delta` in [-12000,12000]. Clicks are move/down/up; drags move while a button is held. Only supply fields belonging to that event type.
5. Use `input.keyboard` with `type:"down"|"up"` and a supported Windows virtual-key `key`, or `type:"text"` and Unicode `text` (maximum 4096 UTF-8 bytes). Input goes to the current application-local logical focus.
6. Poll `input.state` until `pendingEvents` is zero, check errors, then verify the intended product result. `includeTrace:true` requests the bounded delivered-message trace.
7. Always call `input.end {sessionId}` in cleanup, including after failure. It cancels queued presses/drops; it does not undo completed actions.

Private input does not move the OS cursor or control external applications. Physical input to native SnowDesktop hosts is ignored during the private session, while other apps continue receiving it. Do not leave the session active. Unsupported surfaces fail without falling back to system input. Settings-process input is pending (`settingsPrivateInput:0`); its UIA catalog is read-only. `ui.perform`, `ui.pointerState`, `ui.cancelPointer`, UIA Invoke/SetValue and arbitrary HWND dispatch are not part of this device.

Settings page navigation needs no input session. With `settingsBackgroundOpen:1`, use `settings.open` with `activate:false` and observe `app.getState.settingsWindow`. This changes the shared page without bringing settings forward. If the capability is missing, skip background navigation and avoid substituting physical input.

When `api.describe` reports `trayMenu:1`, move the private pointer to the desired anchor, wait until idle, then call `ui.openTrayMenu` with the current `sessionId`. Wait for menu rows in `ui.snapshot` before moving or clicking. Only the SnowDesktop tray menu is available. With `floatingWidgets:1`, find interactive widget windows under `lua-floating` by their layer name and owner `nativeControlKey`. Use a visible hit region inside the frame, avoiding transparent areas. With `barWidgets:1`, target visible `dock-widget` or `status-bar-widget` bounds on standalone and merged bars. Use `stack-indicator` buttons to select a visible stack member. With `nativeDesktopWidgets:1`, use the `native-desktop-widget` frames and their move and resize children for desktop gestures. Settled Lua panels appear under `lua-popup`.

After scrolling the Dock, refresh `ui.snapshot`. Target the intersection of
`bounds` and `clip` for a visible slot to avoid the fixed Start and Search buttons.

With `nativeStorageWidgets:1`, use `ui.snapshot` on the Windows desktop to find
the same storage controls, tabs, search boxes and file slots under
`native-desktop-widget`. Match the current member by the root's
`nativeControlKey` and use the visible control bounds. After tab changes,
stack switches or moves, query again. An absent frame can be hidden, on
another display or in overflow. Check `placement.nativeDesktop` in the
`native-widget` settings catalog before attempting to create a replacement.

For an inline folder preview, use visible `popup` members inside the card.
Click the host's `preview-exit` child to return, then refresh `ui.snapshot`.
Check that the child exists before using it on earlier builds. Never drag an
underlying host member while it is covered by a preview.

With `nativeDesktopDismiss:1` and native storage active, send a private
`input.pointer` move and left down/up at a point on the monitor outside all
SnowDesktop surfaces to dismiss popups and clear selection. A background
press commits an active rename. Cancel the edit first with Escape if the
name must stay unchanged. Check the result with `ui.snapshot`. This does
not click Explorer. Skip the gesture on hosts without the capability.

With `desktopInteractionState:1`, read `app.getState.dragPreviewVisible` during
a held drag and after release. The Shell can take over external previews.
During an authorized storage switch, check `desktopContentMigration.visibleMasks`
in the same response. Expect a mask per work area during actual transfers on
the Windows desktop and zero at rest. Do not toggle storage solely to inspect
a mask without permission to move files.

With `statusBarPresentation:1`, match `app.getState.statusBars` by `monitorId`.
For a standalone bar with `maximizedAppOverlap` active, wait for `registered`
to become false. A covered bar can stay `visible` on the `desktopLayer`.
An edge reveal sets `revealed` and `topmost` without reserving space or
changing `showOnlyWhenSummoned`. Merged bars follow the Dock. On older
hosts skip these checks.

With `calendarPanel:1`, use `ui.openCalendar {sessionId}` on a monitor with
a visible clock using the built-in calendar. Wait for `calendar-panel` rows
in `ui.snapshot`. Click `calendar.next`, `calendar.previous`, `calendar.today`
or a `date:YYYY-MM-DD` by its live bounds. Re-read the rows after each step.
Right-click an `event:` row to inspect its menu. For local recurring events,
upload applies to the entire series. Inspect the editor heading, destination
and repeat mode. Private input cannot save the editor or confirm a deletion.
Cancel only a draft you opened using `calendar.edit.back` or
`calendar.edit.cancel`. Use `ui.dismissCalendar {sessionId}` on the settled
calendar, then end the input session.

With `trayDragPreview:1`, left-click a visible `status-bar-tray` to toggle
SnowDesktop's overflow popup. Wait for `tray-panel` in `ui.snapshot`. Use a
fresh `status-bar-tray-icon` or `tray-panel-icon` rectangle for a private
left-button drag. Check `input.state.hasCapture`, `app.getState.dragPreviewVisible`
and popup visibility while holding, then release to discard the preview.
Icons are anonymous and their IDs are local to the snapshot. Private input
cannot activate an icon, open its application menu or save a new icon order.

With `statusBarControlCenter:1`, find the intended monitor's
`status-bar-control-center` button in `ui.snapshot` and left-click its current
bounds without modifiers. Skip the action if the button is absent. This
operates SnowDesktop's own panel only. With `statusBarPanelState:1`, check
`panelOpen` in that monitor's `app.getState.statusBars` entry for built-in
panels, including resource panels. Click once on empty desktop space outside
the panel and bar. Allow the panel to finish closing before checking the bar.
For a standalone summon-only bar, expect `panelOpen`, `revealed` and `visible`
to clear when no other interaction holds it open.

For an authorized Show Desktop test, check `statusBarShowDesktop:1` and find
the `status-bar-show-desktop` button in `ui.snapshot`. Skip if either is missing.
Use `input.pointer` to left-click the center of the current bounds. The status
bar invokes Win+D, which affects real windows on all monitors. Verify the
transition with `capture.record` and `desktop.inspect`. Check the result and
refresh the bounds before clicking again to restore windows.

With `statusBarMetrics:1`, find `status-bar-metric` buttons by monitor and `nativeControlKey` (`cpu`, `gpu`, `memory`, `processorPower`, `traffic`, `diskIo`). Press the middle button over a readout, move past a neighbor's midpoint and release. This saves the order across monitors. Refresh `ui.snapshot` and check the bounds and `general.statusBar.metricOrder`. Skip this gesture if the capability is missing.

If the readout lists `contextMenu` in `actions`, right-click its center to open the status bar menu. Refresh `ui.snapshot` after hovering each submenu. Check the switch's `value` before clicking and read the corresponding setting afterwards. Skip the right click on older hosts without this action.

With `inputMethodPanel:1` and the SnowDesktop input panel configured, left-click the `status-bar-input-method` button. Wait for visible `input-method-panel` rows. Match the name and language (`value`), and refresh after a wheel event or reopening. The `selected` flag reflects the host's displayed selection. A left click on a row requests a real Windows session input method change. Verify the result in the receiving app. The Windows picker, IME menu and settings links are outside this route.

With `inputMethodPresentation:1`, read `ui.snapshot.inputMethodPresentation` while the picker is open. Compare `firstName` and `selectedName` and check `selectionChanges` even if the opening slide has finished. The first and current selections use `firstKey` and `selectedKey`, separate from `hoveredKey`. Match these to row `nativeControlKey` values within this opening. Empty strings indicate no matching row. This reports committed scenes, including during animation (`opening`). Wait for settled rows to interact. On older hosts only settled rows are available.

With `inputMethodMode:1`, use the separate `status-bar-input-mode` button (`nativeControlKey:"inputMethod"`) to switch conversion mode. Its `value` shows the current bar label, such as 中 or 英. Keep the intended editor focused. A private left click requests a real IME mode change. Refresh the snapshot and verify the result in the editor because the label can lag. Skip this action when the capability or button is absent.

To detach a stack member, press the native move handle or bar item, wait for capture and logical focus, then press Ctrl and move. Check the displayed member via the source frame's `nativeControlKey`. Release the pointer before Ctrl to commit. If the host lacks logical focus, end the private session to cancel.

`ui.dismissMenu` closes an active modern menu once the private event queue has drained. Menu IDs are session-scoped, and names/values are separate fields. Individual component-preview button geometry and some popup/system surfaces remain explicitly pending in the catalog.

With `dockWidgetTooltips:1`, hover a `dock-widget` region that provides a tip on a standalone or merged Dock. Wait for the hover delay and use `capture.screenshot` to check the tip alongside any visible `stack-indicator` buttons.

With `choiceDialogs:1`, check `ui.snapshot.choiceDialog` for an open desktop confirmation.
Inspect its title, bounds, theme and repeatCount. To cancel your own prompt, wait for
the gesture and menu to finish and call `ui.dismissChoiceDialog {sessionId,id}` with
the exact current dialog ID and `canDismiss:true`. Recheck that it closed before
ending input. Startup, settings and permission windows are separate.

For a layout selected from a secondary bar, check for `desktopStyleScope:1`
and read `ui.snapshot.choiceDialog.desktopStyleScope` before choosing a target.
Check the layout in `content` and the localized `here` and `all` labels.
After the gesture and menu finish, call `ui.selectDesktopStyleScope` with
the current `sessionId`, dialog `id` and `scope` set to `here` for the clicked
display role or `all` for all connected monitors. Each role uses its own
preset options. Read back Dock and status bar settings and check for a new
prompt. Other confirmations, including disabling Dock, remain cancel-only.

## Screen capture

- `capture.screenshot {monitorId?,includeSystemCursor?}` starts a PNG task. Omitting the monitor selects the primary display; cursor inclusion defaults to false.
- `capture.record {monitorId?,includeSystemCursor?,durationMs,fps}` records a real monitor as H.264 MP4. Duration: 100..120000 milliseconds; frame rate: 1..60; actual even dimensions up to 3840x2160. Wait for `captureStartedUnixMs>0` and at least one output frame before beginning the demonstrated action.
- Poll `capture.state {id}` until `completed`, `failed` or `cancelled`. `capture.cancel {id}` requests cancellation; continue observing the terminal state. Only the latest capture task is queryable.

Capture includes all visible content on the selected monitor, including other applications. Confirm the intended screen and content with the user's task before recording. Outputs use fresh UUID directories under the active data directory's `Automation/Captures/`. The client cannot choose an arbitrary output filename. State includes paths, timestamps, frame statistics and provenance; cancellation/failure may retain partial output and diagnostics.

## Fixed-data exports

`preview.describe` returns scene schema, supported actions, bounds and a complete example. Use that result to construct `preview.render {scene}`, then poll `preview.state {id}`; cancel with `preview.cancel {id}`. Scenes use fixture data and virtual time; they do not edit the live desktop or prove end-to-end user interaction. Supported native surfaces include collections, file categories, folder mappings, popups, Dock, status bar and Quick Navigation. Output is limited to 3840x2160, 30 seconds and 60 fps, with a further work budget. Results live under `Automation/Demos/` and include scene, poster, sampled frames, silent MP4 and manifest. Arbitrary external programs, personal-file operations and Lua packages are outside this scene schema.

Automation output directories are temporary. The host keeps finished captures and demos for 30 days and incomplete runs for 7 days after the most recent write. Copy files you want to retain to your own destination.
