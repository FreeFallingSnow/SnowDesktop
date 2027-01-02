# Application control IPC v1 (unreleased)

The complete, normally running SnowDesktop host exposes one local JSON-RPC
endpoint. Scene replay and future Skill adapters use the same public pipe.
Settings-child and privileged-helper IPC remain private. This contract has not
been released; the former system-input playback endpoints have been removed.

## Application-private pointer

Capability `privatePointer:1` provides a software input device owned by the
application UI thread. It never moves the OS cursor, injects `SendInput`, or takes
system capture/focus. Normal physical operation keeps its existing Win32 path
when there is no private session. During a session, SnowDesktop native hosts
ignore physical pointer/keyboard input. Other applications receive it normally.
By default a thin, click-through border marks every display during private
input, including single-monitor sessions. The user can change **Show a border
during automated input** in **Settings > Agent Operations** at any time.
`general.showAgentInputBorder` is read-only over the control interface. Hiding
the border leaves input isolation and desktop passthrough unchanged.
`showCursor:false` hides the cursor and trail only. End the session promptly
to release input and clear the edges.

- `input.begin {monitorId,x?,y?,showCursor?,crossMonitor?}` starts a fresh session on
  one entry from `capture.monitors`. Coordinates are physical screen pixels, including
  negative monitor origins. Supply x/y together, or start at the monitor center.
  `showCursor` defaults to true. The returned `sessionId` identifies this lifetime.
  By default moves stay on the starting monitor. With capability
  `crossMonitorPointer:1`, pass `crossMonitor:true` to drag across displays in a
  single session. Start inside the named monitor. Each move must land on a
  connected display. Points in gaps return `private_pointer_outside_bounds`.
  A change in display IDs, primary display or bounds ends this multi-display
  session with `display_changed` on the next input event. Query `capture.monitors`
  again before restarting. `input.state` reports the starting `monitorId`,
  the `crossMonitor` flag and the current screen coordinates.
- `input.pointer {sessionId,type,...}` queues one raw event. `type:"move"` needs
  integer x/y; `"down"` or `"up"` needs `button:"left"|"right"|"middle"`;
  `"wheel"` needs a nonzero integer `delta` in [-12000,12000]. Fields from another
  event type are rejected. Build a click with move/down/up; build a drag by moving
  while a button is held. Repeated presses use normal double-click thresholds.
- `input.keyboard {sessionId,type,key?,text?}` queues private keyboard input for
  the current logical focus. `type:"down"|"up"` needs a supported Windows virtual
  key code (including Ctrl, Shift, Alt, navigation/editing keys and letters).
  `type:"text"` needs a nonempty valid Unicode `text` string of at most 4096 UTF-8 bytes
  without NUL. It delivers ordinary WM_CHAR messages; it does not paste via the
  clipboard, set a search value or rename an object directly. To create a
  Collection Group or File Group, drag one compatible component onto another
  and release with no modifiers. To merge two Collections or two Desktop Files
  components, hold Shift through the pointer release, then release Shift.
  Missing or changed logical focus fails rather than typing into another host.
  Capability `privateKeyboard:1` advertises this extension.
- `input.state {includeTrace?:boolean}` returns coordinates/buttons, logical
  hover/capture/focus flags, sequence, pendingEvents and errors. A bounded trace
  records the actual messages delivered to real application windows. Events are
  asynchronous: wait for pendingEvents=0, inspect error and verify product state.
  Input delivery alone does not establish that the intended business action ran.
- `input.end {sessionId}` cancels queued input and native presses without sending
  an accidental click/drop, clears hover/capture and hides the decorative cursor.
  It does not roll back a completed action. Always end a recording session.

Presentation uses an independent monotonic clock while a session is idle, so
trails and click rings fade without inventing input samples. Embedded native
editors retain their actual offscreen HWND and renderer; private capture maps
screen coordinates through their visible owner/frame, and focus uses their
ordinary native focus messages without changing the system keyboard queue.

`app.getState` identifies `runtimeMode:"complete-desktop-host"`, the effective
`dataDirectory` and `desktopDirectory`, `debugProfile` and `demoModeEnabled`.
Record these together with the authenticated server EXE identity when validating
real-file demonstrations. A test utility can prepare a copy of an existing demo
desktop; it must not substitute generated preview fixtures for the article data.

With capability `navigationWindow:1`, `app.getState.navigationWindow` reports the
visible Quick Navigation host, including during a closing transition. It is
`null` while hidden or if the native rectangle is unavailable. Its `bounds`
are the outer window rectangle in physical screen pixels (left, top, right,
bottom). Compare these with `capture.monitors`, and use the navigation pane in
`ui.snapshot` for panel bounds and input. `foreground` checks the Windows
foreground window independently of private input focus. Wait for both
`navigationAnimating` and `navigationWindow.resizing` to clear before comparing
settled geometry.

The private device routes coordinates through the real desktop, widget, popup,
Quick Navigation, Dock, modern menus and their product component-preview window
procedures. Existing native hit
testing and control handlers decide which control responds. IPC does not accept
an element command, arbitrary HWND or external target. Hover state, button state,
logical capture/focus and timers read the same private device. The demo cursor
only visualizes those delivered events. Moving to an unsupported region never
falls back to operating the system mouse. Monitor geometry changes end the
session with an explicit error. Settings-process input is a separate pending
adapter; its read-only catalog is not proof of pointer support.

`settingsPrivateInput:0` explicitly identifies that unsupported boundary. The
WinUI Island does not turn posted Win32 mouse messages into its real button
hover/press/release pipeline. System-wide input injection and UIA Invoke/SetValue
are not fallback paths for this private device.

The preview companion is the exact HWND supplied by the active menu on the
owner UI thread. It receives the same raw move/down/up input and normal preview
option/apply handlers; class-name discovery cannot add another input target.
`ui.snapshot` reports its physical window rectangle as
`component-preview/active` (`surface:"component-preview"`). The current catalog
marks `component-preview-button-catalog` pending: individual preview button
geometry is not exported yet. A replay may use the actual captured window to
choose coordinates within that rectangle. This is the product's interactive
preview before adding a real component, rather than an offline export renderer.

## Element discovery

`ui.snapshot {}` returns snapshotRevision, coordinateSpace, coveredSurfaces,
pendingSurfaces and visible native element geometry/state. Opaque IDs identify
models for inspection; actions describe pointer affordances. Use the current
visible rectangle to choose a coordinate, then send raw private pointer events.
When desktop content is hidden on the software desktop, `ui.snapshot` keeps
only retained desktop icons and widgets as input targets. Use `desktop.inspect`
to read the underlying layout, including hidden items.
With capability `nativeDesktopWidgets:1` the private device also routes to the
active native desktop widget windows. Snapshot roots use surface
`native-desktop-widget` with move and resize children on unlocked frames.
With `nativeStorageWidgets:1` this surface also includes storage widgets when
`nativeStorageWidgetsEnabled` is active. Children use the same member, search,
tab and button hit regions as the software desktop. The root ID identifies
the frame. Its `nativeControlKey` identifies the displayed member. Hidden
and overflow widgets have no interactive frame. On Windows a 1×1 storage card uses a compact preview, preserves the software icon preference and omits icon mode from editable settings. Use `settings.catalog` with
a `native-widget` target to inspect the independent placement.
Lua desktop view nodes use `lua` and the active member's ID. A widget running
only on a bar or in a panel has no interactive desktop node at its former
bounds. Use the visible `dock-widget` or `status-bar-widget` node for bar
input. A retained desktop view still has its own nodes. A settled component
panel uses `lua-popup`. These bounds are screen pixels on the selected display.
On both desktop surfaces, storage members retain their IDs when folded or
scrolled away. Only members intersecting both the content viewport and the
current frame report visible. Use the intersection of bounds and clip for input.
Dock slots use the magnified scroll viewport for `clip`. Fixed buttons retain
their own hit area. Fully clipped slots keep their IDs and report `visible: false`.

With capability `nativeDesktopDismiss:1` and native storage active, an
`input.pointer` press on a monitor outside SnowDesktop controls invokes
SnowDesktop's desktop background handler. It clears selection, closes
nonmodal popups and finishes an active rename, subject to the normal drag
and modal guards. No click is sent to Explorer or other applications.
Older hosts may reject this target.

With capability `desktopPresentationState:1`, `desktop.inspect` exposes
`items[].iconAvailable` (a cached bitmap) and `iconLoading` (initial load in
progress). These may both be true while an existing bitmap is retained.
`widgets[].nativePresentation` is present on an active Windows desktop frame.
`contentVisible` reports whether the last submitted frame contains content,
`occluded` reports full coverage, and `dragging` indicates a native handle drag.
`contentId` is the current member or an empty string while a drop hides the
source. `showOnHoverOnly` is the owner's visibility preference. A transparent
hover target can still have a hit region in `ui.snapshot`. These samples do
not contribute to the layout revision.
With `nativeWidgetHoverState:1`, `nativePresentation.hovered` tracks pointer
presence on the native frame and `visibleHeight` reports its current panel
height in physical pixels, excluding the rim. Compare these with `contentVisible`
before entry, during expansion and after leaving. A selection, drag or open
popup can retain content after the pointer leaves.

With `softwareWidgetPresentation:1`, `desktop.inspect` includes
`widgets[].softwarePresentation` on software desktop owners with layout bounds.
For a stack the sample follows the displayed surface. `showOnHoverOnly` is the
owner's preference. `inlineFolderPreview` includes restored, inactive previews.
`hasComposition` distinguishes a missing composition child from a retained
hidden one. `contentVisible` means the child is enabled and its content clip is
open. `occluded` reports full coverage tracked on that child. These values
exclude final monitor blending and do not affect `layoutRevision`.

With `nativeWidgetOrder:1`, `desktop.inspect.nativeWidgetOrder` is available
on the Windows desktop while the native layer exists. `shown`, `topmost` and
`unpaired` count presented widget windows, topmost content windows and
backdrops separated from their content or in a different band. `protecting`
is the current Show Desktop guard. `sequence` changes for a new guard.
The last guard retains its placement `passes`, passes anchored with a tagged
outgoing image (`withAnimation`), checks postponed for ordinary-band images
(`deferred`) and rejected placements (`failures`). These UI-thread samples
exclude compositor frames and do not change the layout revision.

`app.getState.desktopContentMigration` reports the same `running`, `storing`,
`completed`, `total` and `locationLocked` as Desktop Content settings. During
preparation `running` is true with `total` zero. While running, `storing` is
true for moving into storage and false for returning to the personal desktop.
Completion counts attempted operations. Inspect membership to verify results.
With `desktopInteractionState:1`, `desktopContentMigration.visibleMasks` counts
visible work-area masks during a storage switch on the Windows desktop.
`app.getState.dragPreviewVisible` reports visibility of the host drag preview
window. It excludes the separate Shell drag image during external drag and
drop. These fields describe window visibility, not pixel coverage by other apps.

With capability `floatingWidgets:1`, visible interactive Lua floating layers
use surface `lua-floating` and the layer ID as their name. The frame can
contain transparent space. Only the host's actual input region accepts input.
The owner instance ID is in `nativeControlKey`. On `native-desktop-widget`,
`dock-widget` and `status-bar-widget` this field identifies the displayed member.
During Ctrl detachment the source previews the remaining member, while
`widgets.list` keeps the committed selection until drop. For a private drag,
press the move handle or bar item first to establish logical focus, then
hold Ctrl through the pointer release. This does not activate the OS window.

With capability `barWidgets:1`, visible widget hit regions on standalone
and merged bars use surfaces `dock-widget` and `status-bar-widget`. The active
member's ID identifies the content. Visible `stack-indicator` buttons expose
the member they select and the current selection. Use the live bounds with
private input. This capability covers widget items only.

With `dockWidgetTooltips:1`, standalone and merged Dock widgets use the
private pointer for hover tips. Move over a widget region that provides a tip,
allow the hover delay to elapse and inspect `capture.screenshot` on that
monitor. The tip itself is not an input target.

With `statusBarPresentation:1`, `app.getState.statusBars` has one entry per
configured bar, identified by `monitorId`. `merged` marks Dock-owned strips.
`registered` reports the Shell AppBar registration. `visible` measures native
window visibility, including a window covered by another app. `topmost`
reports the native band. `desktopLayer` verifies placement below ordinary
applications and above the desktop for a bar yielding its space.
`showOnlyWhenSummoned` is the per-display preference. `maximizedAppOverlap`
reports the separate maximized-app rule. `revealed` is a temporary reveal.
Registration and placement can settle after the rule changes.

With `statusBarPanelState:1`, each entry in `app.getState.statusBars` includes
`panelOpen`. It reports whether a built-in panel holds that monitor's bar,
including its closing animation and any queued replacement. A click outside
can clear `revealed` before `panelOpen` clears. Read `visible` separately after
the bar finishes moving. Windows flyouts and widget panels are excluded.

With `calendarPanel:1`, `ui.openCalendar {sessionId}` opens the built-in
calendar from the visible clock on the private pointer's monitor. It requires
an idle session, no other open panel and a clock configured for SnowDesktop.
Wait for settled `calendar-panel` rows in `ui.snapshot`. Use `nativeControlKey`
for `calendar.previous`, `calendar.next`, `calendar.today` and `date:YYYY-MM-DD`.
The selected date is marked `selected`. Right-click an `event:` row to open
its real menu. The editor exposes visible labels and values for inspection.
Use `calendar.edit.back` or `calendar.edit.cancel` to return. Private pointer
input does not submit the editor or confirm deletion. After returning to the
calendar, `ui.dismissCalendar {sessionId}` closes the settled panel.

With `statusBarControlCenter:1`, `ui.snapshot` lists a visible, unmasked
`status-bar-control-center` button with `nativeControlKey` set to `controlCenter`
when the configured action opens the built-in Control Center. A private left
click toggles that panel. Windows Quick Settings, wheel volume changes and
device controls inside the panel are outside this route.

With `statusBarShowDesktop:1`, `ui.snapshot` exposes the status bar's Show Desktop
strip as a `status-bar-show-desktop` button with `nativeControlKey` set to
`showDesktop` when enabled and available. Hidden and game-masked items are
omitted. A private left click on its live bounds invokes the same Win+D action
as a physical click. This can minimize or restore real windows across monitors.
Check the resulting desktop state before another click. Skip this operation
when the capability or button is absent.

Widget readouts on the status strip retain their `status-bar-widget` or merged
`dock-widget` identity. Their `value` is the visible text for that monitor
and rotation phase. Use the placement ID for menu, click and reorder actions.

The six switches under `general.statusBar` (`cpu`, `gpu`, `memory`, `processorPower`,
`traffic` and `diskIo`) reflect placements in the current layout. Turning a switch
off removes the matching status-bar placements only. Turning it on creates a
missing placement. Modes and monitor preferences survive removal. A placement
can exist on a hidden bar. Use `ui.snapshot` to check what is visible. Reading
settings or refreshing the bar never recreates missing items.

With `statusBarMetrics:1`, native readouts on standalone and merged bars appear
as `status-bar-metric` buttons. Match `nativeControlKey` to `cpu`, `gpu`, `memory`,
`processorPower`, `traffic` or `diskIo` on the intended monitor. The `value` field
contains the displayed readings. Hidden or game-masked items are omitted.
Drag with the middle or left button past a neighbor's midpoint to preview the
order. Release to save the shared `general.statusBar.metricOrder`. A middle click
alone does nothing. A left click invokes the configured action. Refresh the
snapshot after reordering. If the metric advertises `contextMenu`, a private
right click opens its status bar context menu. Refresh `ui.snapshot` for each
submenu and read the switch state from the menu entry's `value`.

With `inputMethodPanel:1`, a visible layout selector configured for SnowDesktop's
own panel appears as a `status-bar-input-method` button with
`nativeControlKey:"inputMethodLayout"`. Left-click it, then wait for
`input-method-panel` items. Only visible rows of the settled list are exposed.
Each row gives the profile name, language in `value`, and the selection shown
by the panel. Row keys are local to that list. Refresh after scrolling
or reopening. Left-clicking a row runs the normal close, focus restoration and
Windows input switch request. This product action can change the session input
method. Check the receiving application to confirm the switch. Reopening the
list only shows the host's view. The Windows picker, IME context menu, settings
links and notification icons are outside this route.

With `inputMethodPresentation:1`, `ui.snapshot` also reports an optional
`inputMethodPresentation` object while the host picker is open, including
during its opening animation (`opening`). The first committed scene supplies
`firstKey` and `firstName`. The latest committed scene supplies `selectedKey`,
`selectedName` and `hoveredKey`. Keys match row `nativeControlKey` values in
the same opening. Empty strings mean no corresponding row. `selectionChanges`
counts changes of the selected key across committed scenes since opening.
These are read-only observations of the host, independent of the element
catalog's `snapshotRevision`. They do not describe Windows state or individual
display frames. Wait for actionable rows before clicking. Clients without
this capability can inspect settled rows only.

With `inputMethodMode:1`, a visible conversion mode indicator appears separately
as a `status-bar-input-mode` button with `nativeControlKey:"inputMethod"`.
Its `value` is the displayed label (for example, 中 or 英). A private left click
requests a real mode change for the active IME. Keep the intended editor focused
and verify its actual mode, since the displayed label may reflect an earlier
sample. Skip this action when the capability or button is absent.

With capability `trayMenu:1`, invoke `ui.openTrayMenu {sessionId}` after the
private pointer is idle. The accepted request queues SnowDesktop's own tray
menu at the current pointer. Wait for `ui.snapshot` to show the menu, then
send normal private input or dismiss it. This command only opens SnowDesktop's menu.

With `trayDragPreview:1`, `ui.snapshot` exposes the SnowDesktop overflow button
as `status-bar-tray` and the settled popup as `tray-panel`. Left-click the button
to toggle the popup. Visible icons use `status-bar-tray-icon` or `tray-panel-icon`
with anonymous snapshot-local IDs and a single `drag` action. Use private left
down and move, then check `app.getState.dragPreviewVisible`, pointer capture
and the current popup surfaces before left up. Private release discards the
preview. Icon clicks, context menus, third-party activation and persistent
reordering are unavailable. Explorer's tray is outside this interface.

The removed `ui.perform`, `ui.pointerState` and `ui.cancelPointer` are unavailable.

Capability `nativePopupControls:1` adds the settled native storage popup as
`surface:"popup"`, with its own `popup/<widget-id>` root. Member bounds and
clipping use the active popup layout, rather than the source widget's desktop
slots. Categorized search, view/date toggles, category tabs and group controls
use the same native hit-test regions as pointer input. Dock folder sort buttons
are included. Querying restores the native view's previous frame projection.
For an active inline folder preview, the popup members use the hosting
card's window and visible frame. Covered host members report hidden. The
host title exposes a clickable child with `nativeControlKey:"preview-exit"`
while the preview is open. Query again after exiting or switching cards.
Wait for `app.getState.popupAnimating:false` before resolving targets. Closing
the popup retires its nodes. Fan layouts and remaining popup detail
controls are still outside this catalog and remain reported as pending.

While the production rename editor is visible, `rename/editor` has
`surface:"rename"`, `role:"edit"`, its actual physical window rectangle,
current text and logical focus. Click that rectangle, then use raw
`input.keyboard` events to edit; this catalog does not provide a value setter
or a rename command. Values longer than 4096 UTF-16 units are marked by
`rename-editor-value-truncated` in `pendingSurfaces`.
The exact live rename HWND is accepted only on the application's own process
and UI thread and only while it is a known interactive text host. A desktop
embedded below Explorer's WorkerW can have that popup's native owner promoted
to the Shell; this does not make WorkerW an input target.

`nativeWidgetControls:1` covers native view/date buttons, category/source tabs,
detail headers/dividers and common frame controls. Geometry comes from the real
renderer and widget hit test. `nativeControlKey` is independent of translations.
Catalog coverage does not claim acceptance of every control or every state.
Other native status-bar/system controls, extra popup/search-result controls, system and
external windows remain explicit coverage boundaries.

## Monitor screenshots

`api.describe.capabilities.monitorCapture:1` advertises the asynchronous screenshot
extension. Runtime availability still depends on Windows Graphics Capture, the
interactive session and graphics support.

- `capture.monitors {}` returns monitor IDs, primary flags and physical screen
  rectangles. It does not activate or rearrange windows.
- `capture.screenshot {monitorId?:string,includeSystemCursor?:boolean}` starts one
  screenshot task. Omit `monitorId` to select the primary monitor, or use an exact
  ID from `capture.monitors`. `includeSystemCursor` defaults to false; a visible
  SnowDesktop demo-cursor layer remains part of the composed screen. This avoids
  adding the hardware cursor a second time. It captures the selected monitor's
  complete composed desktop, including other visible application windows.
- `capture.state {id}` returns the latest task's status, error, monitor/bounds,
  dimensions, start/finish Unix milliseconds, frame timestamp in 100ns units,
  source process ID and PNG path. Timestamps exceeding JSON integer precision are
  decimal strings. Poll until `completed`, `failed` or `cancelled`. Only the latest
  task's state is retained; completed files remain available on disk.
- `capture.cancel {id}` requests cancellation of the current task. It is safe to
  call after completion. Poll state for the terminal outcome. A PNG already
  atomically written during cancellation may remain in that task's directory.

Outputs go into a newly created UUID directory under the current data directory's
`Automation/Captures/`; callers cannot supply a destination filename or overwrite
an existing capture. GPU readback and PNG encoding run on a windowless MTA worker,
keeping UI/input dispatch available. Capture can run during a private input
session. Screenshots use SDR BGRA8/PNG. Frame acquisition times out after five seconds. Unsupported
cursor exclusion fails explicitly instead of silently including a system cursor.

## Real monitor video

Capability `monitorRecording:1` adds `capture.record {monitorId?,includeSystemCursor?,durationMs,fps}`.
Duration is 100..120000 real milliseconds; rate is 1..60 fps. The complete selected
monitor is captured at its actual, even pixel dimensions up to 3840x2160. There is
one WGC capture session, real DWM composition and no preview-model renderer. Wait
for `captureStartedUnixMs>0` and at least one output frame before starting actions.

Use `capture.state` and `capture.cancel` as for screenshots. Recording state adds
`kind:"recording"`, `source:"wgc-monitor"`, frames/capturedFrames/duplicatedFrames/
discardedFrames, first/last WGC frame timestamps, actual elapsed time, encoded
duration and manifest/frame-map paths. Integer counts and 100ns timestamps are
decimal strings. Each output frame maps to a real acquired frame in frames.csv;
repeated frames are explicit. The CFR length can round up by one frame. Capture
waits for the full requested real duration, independently of that rounding.

The UUID output directory contains H264 MP4 and provenance. Cancellation or
failure retains diagnostics/partial output without reporting completed. Changed
monitor geometry, a closed capture source or an encoder falling behind the real
clock fails explicitly. Capture includes visible external content on the chosen
monitor: prepare the isolated real desktop and verify the target screen first.

## Modern menus

`capabilities.menus:1` adds visible modern popup menus to the element catalog.
`surface:"menu"` elements include each popup pane, ordinary/quick/inline commands,
submenu entries and text fields. Bounds and clipping use the menu controller's
actual painted item rectangles, scroll offsets and viewport. IDs include a menu
session and command/model reference; take a new snapshot after filtering or
opening a cascade. Closing and reopening a menu creates a new session identity.

Capability `menuControlValues:1` separates a menu entry's plain `name` from the
value or shortcut painted after its tab separator in `value`. Editable entries
keep their actual editor text in `value`. This corrects the unreleased v1
catalog: callers that matched the former combined name must match name/value
separately. `nativeControlKey` is a session-independent path through the current
menu definition, using `command/<id>/<occurrence>` segments, or a deterministic
UTF-16 label hash when no command exists. Occurrences count every nonseparator
definition entry, including disabled or scrolled-out entries, and submenu paths
include their parent. Command keys are locale independent; label fallback keys
are only stable within the same locale and menu definition. These keys locate
geometry; they do not execute commands.

Use advertised `click` and `hover` actions for menu items, and `scroll` on a popup
pane. Submenu entries expose `expanded`; wait for the cascade before querying its
items. Menu text editing requires the corresponding private keyboard adapter.

`ui.dismissMenu {}` closes the active modern menu without selecting a command.
Wait for the private pointer event queue to drain first; pending input returns `busy`.
`app.getState.menuOpen` indicates whether a modern menu is still active. Query and
pointer dispatch continue through the menu's existing nested event pump. Native
system-menu fallbacks and external dialogs remain outside this menu adapter.

With capability `choiceDialogs:1`, `ui.snapshot.choiceDialog` is present while
the desktop thread shows a shared confirmation. It includes an opaque per-opening
`id`, `title`, screen `bounds`, `theme` (`light`, `dark` or `high-contrast`),
`repeatCount` for additional requests while open and `canDismiss`. Read these
live fields on each query independently of the element snapshot revision.
Private clicks inside the dialog cannot reach its actions or the desktop below.
After the gesture and menu finish, `ui.dismissChoiceDialog {sessionId,id}`
requests the same cancellation as closing the window. Use the exact current
ID from a dialog opened during private input with `canDismiss:true`. A pending
gesture returns `busy` and an unavailable or stale ID returns `dialog_not_found`.
Recheck the snapshot before ending input. Permission workers, startup processes,
settings and external dialogs are outside this interface.

With `desktopStyleScope:1`, the layout picker opened from a secondary bar
during private input exposes `ui.snapshot.choiceDialog.desktopStyleScope`.
Read its localized `content`, `here` and `all` labels. After the menu and
gesture finish, `ui.selectDesktopStyleScope {sessionId,id,scope}` selects
`here` (the clicked display role) or `all` (all connected roles). This uses
the live picker button and the current session and dialog IDs. Check the
resulting settings and any new dialog. Selecting the scope cannot approve a
Dock shutdown, an animation change, a permission grant or another prompt.

## Connection

### Offline preview composition (not a complete running desktop)

Capability `previewRender: 1` adds `preview.describe {}`, `preview.render {scene}`,
`preview.state {id}` and `preview.cancel {id}` to this endpoint. `preview.describe` returns
the supported schema, bounds, surface/action lists and an editable complete
example. Scene schema version 1 is independent of the pipe protocol and Lua API.

A scene fixes locale, appearance, clock text, canvas, frame rate, named fixture
items, surface layout and an ordered timeline. Supported native surfaces are
collections, file categories, folder mappings, collection popups, Dock, status
bar and Quick Navigation. Fixture items contain display text, glyph/color and
category data. Popup and navigation layouts preserve their native aspect ratio
and fit within the configured scene rectangles; other widgets lay out directly
in their configured bounds. Fixture items do not reference personal files. Export does not load or
replace the live desktop layout. `locale:"system"` is rejected; the chosen
language must be installed in the host. Canvas dimensions are even, up to
3840x2160; duration is at most 30 seconds, 60fps, with a further work budget.

Timeline actions use virtual milliseconds: cursor movement/press/release,
surface show/hide/move/resize, grid/list presentation, search text and category.
They update the private native render model. These exports demonstrate native
presentation with fixed data; live end-to-end operation checks use `input.pointer`
and observable product state. The render clock advances by frame index, with
native popup motion and the same pointer interpolation/cursor artwork. Idle
frames continue animating trails and click rings. Arbitrary programs, shell
file operations, external windows and arbitrary Lua packages are outside the
offline scene schema.

Capability `demoElementTargets: 1` extends `cursor.move` with
`{atMs,action:"cursor.move",durationMs,target:"work",element:"view"}` instead of
`x,y`. `target` names a collection/files/mapping surface; `element` is its native
control key, such as `view`, `search`, `open`, `category/documents` or
`header/name`. The worker resolves its visible hit-tested center at arrival time
using the configured layout and presentation state, then records the endpoint in
manifest `resolvedTargets`. Unknown, hidden or unavailable controls fail the
export; coordinates are not guessed. Existing XY moves remain supported. A
collection's optional `scrollContainer:false` selects its native mosaic/Show all
presentation; the default remains `true` for existing scenes. These changes are
additive within scene schema 1 and do not alter Lua APIs.

`surface.view` follows native presentation: scrolling collections, files,
mapping and popups use their list/grid view; navigation uses its native collapsed
list versus expanded grid (native search rules still apply). A mosaic collection
has no list toggle, so `surface.view` on `scrollContainer:false` is rejected.
Interactive scene previews use the configured pointer for native button, tab
and search-box feedback; static noninteractive previews keep that feedback off.

Rendering runs in an owned instance of the existing private preview host. The
live host returns immediately with a task ID; poll state for `completedFrames`,
`frames`, terminal status and a result manifest. Only one export runs at a time;
only the latest task remains queryable. Cancel terminates that owned worker job,
preserving earlier outputs. Failed/cancelled directories retain diagnostic or
partial files and never count as a completed export.

Each run creates a new UUID directory under `data/Automation/Demos/` containing
`scene.json`, a native PNG `poster.png`, sampled frame PNGs, `video.mp4`, progress
and result JSON. The manifest records canvas/rate/frame count, host EXE and scene
SHA256, output hashes and sampled-frame times. H264 output is SDR BT.709 with no
audio; Media Foundation is loaded only for export. Missing media components are
reported as an export failure without adding a desktop-startup dependency. PNG
pixel repeatability must be checked on the actual host/font/graphics environment;
the manifest does not claim identical MP4 bytes across codecs or machines.

### Settings window automation

With `settingsBackgroundOpen:1`, `settings.open` defaults to `activate:false`.
A new window is shown below existing windows without requesting foreground
activation. An existing window keeps its stacking order and minimized state.
The request still changes the selected page in the shared settings window.
Use `activate:true` only for a requested foreground handoff. Older hosts
without this capability may raise settings even when the client omits
`activate`. Skip opening settings on those hosts for background work.

After acceptance, check `app.getState.settingsWindow` until `pending` is false
and `page` matches the expected controller page key. `page` is empty when the
window is hidden or its controller session is inactive. `visible` includes
minimized windows. Check `minimized` separately. `foreground` includes owned
settings surfaces. This state does not measure rendering or animation completion.
For example, `settings.open {"page":"appearance-theme","activate":false}`
opens the appearance theme page without a pointer or keyboard session.

Capability `settingsAutomation: 1` adds `ui.settingsRefresh {}` and
`ui.settingsState {id}`. Open settings normally, request a refresh, and poll its
task until `completed`. Then `ui.snapshot` includes the cached `settings` surface.
Refresh is read-only with respect to product settings. It replaces the previous
settings catalog; one query/action may run at a time. Only the latest task ID is
retained. `elementCount`, `truncated` and timestamps describe the query boundary.
The catalog is limited to 256 controls, 32 levels and a five-second traversal
budget, with UIA connection/transaction timeouts. A partial query is explicit.

The UIA worker currently provides read-only geometry and state for the owned
settings-process window. Direct Invoke/SetValue automation has been removed.
Settings mouse demonstration must use the settings process's own input adapter;
a UIA pattern action is not a substitute for a hover/press/release sequence.
This adapter is pending and must be validated on the actual XAML island.

The advertised capability value is `settingsPrivateInput:0`; clients must not
infer input support from the presence of `settingsAutomation:1`.

### Agent guidance and access

Enable **Settings > Agent Operations > Allow agent access** on the local
SnowDesktop installation before connecting. The setting defaults to off for
new and existing profiles without an explicit choice. While off, the local
endpoint returns JSON-RPC error `-32000` with
`error.data.code: "agent_operations_disabled"` and instructions to enable it
locally. This response also applies to `api.describe`. A client cannot turn
access on through the endpoint. Turning it off ends private input and cancels
active capture and fixed-data export work. Operations already completed keep
their results.

With access enabled, `api.describe` advertises `settingsGuidance:1` and returns
an English `guidance` object describing feature areas and discovery paths.
`settings.catalog` returns English `description` annotations alongside the
settings they describe, including nested controller fields, native storage view
fields, Lua host appearance arguments and Lua internal settings that declare an
`agentDescription`. Descriptions supplement the field constraints and the
target's current availability. A missing annotation means no behavioral
description is supplied for that field.

Maintain descriptions with the setting's real behavior. Trace the controller
or component binding through validation, save and final effect. Describe stored
units, meaningful enum values, dependencies, overrides, availability and side
effects when they change how to operate the setting. The controller catalog
projects descriptions from `control_settings_guidance.h` and checks the field
bindings of documented types at compile time. Native field catalogs own
descriptions for specialized targets. First-party components maintain English
descriptions in the same Lua declaration as the field.

Keep agent-settable product properties tied to controls available in the app.
Keep internal native presentation flags in the layout model and rendering path.

When `api.describe` advertises `settingsSearch:1`, call `settings.search` with
an English keyword query such as `{"query":"above the first row","limit":5}`.
Each whitespace-separated term must appear in the field path, target kind,
description or Lua instance name. English letter case is ignored. Exact field
names rank first, followed by matches in field paths and descriptions.
Results include the description and its target and field path. An `action`
identifies a settings action argument, such as a Lua appearance field.
For a result marked `requiresTargetId`, select the relevant instance before
requesting its catalog. Use the concrete catalog to verify current
availability, constraints and revision. The default limit is 12, the maximum
is 50, and `offset` advances through the same query's ordered matches.

Search reads shared host field metadata and descriptions declared by loaded
Lua instances. It returns no setting values. `unavailableWidgetCount` reports
instances whose Lua declarations are unavailable at search time. A field
becomes searchable when its catalog metadata supplies a description.

### Direct settings access

Capabilities `directSettings:1` and `settingsSchema:1` add semantic settings
access to this same endpoint. These methods do not use UIA, simulate clicks,
open the settings window, or write configuration JSON behind the controller.
They reuse the application's settings controller and the existing native
services. This is independent from the currently unsupported WinUI private
pointer adapter. The pipe protocol major and Lua component API remain unchanged.

| Method | Parameters | Result |
| --- | --- | --- |
| `settings.search` | `{query,offset?,limit?}` | Ranked matches across the host's documented settings and loaded Lua instances |
| `settings.catalog` | `{target?,offset?,limit?}` | Without a target, target kinds and current native/Lua instance identities; with a target, current values, fields, constraints and available actions |
| `settings.get` | `{target,offset?,limit?}` | Current target values and opaque `revision` |
| `settings.update` | `{target,ifRevision,changes}` | Apply a named field patch through its native owner |
| `settings.reset` | `{target,ifRevision,keys?}` | Restore supported fields to their native defaults |
| `settings.action` | `{target,ifRevision,action,arguments?}` | Execute one explicitly described native operation |

`target` is a named object `{kind:string,id?:string}`. IDs are product model
identities, never HWNDs or private RPC names. Field names in these public named
objects are stable API names even where their explicit bindings are shared with
the internal same-executable value transport. Renaming a bound C++ member must
preserve its public key or be treated as a public API change. The API never
accepts a type name, binary frame, positional tuple, arbitrary method, script,
or configuration-file path as a settings dispatcher.

| Target kinds | Existing native owner and scope |
| --- | --- |
| `global`, `personalization`, `dock`, `navigation`, `general`, `category`, `desktop` | Complete controller value domains, including nested materials, status-bar, taskbar, navigation engines, hotkeys and category rules |
| `pages`, `page` | Current desktop pages, page names, grids, order and impact-aware page operations |
| `debug-environments`, `debug-environment` | Named isolated environments, current selection, desktop binding and explicit switch/reset operations |
| `widget` | One existing Lua instance's declared settings, host appearance, presets and opaque setting channels |
| `native-widget` | One existing native storage component's appearance, content view, category/group preferences and native actions |
| `packages`, `package`, `agent-skills` | Installed package enable/override and exact-scope permission preferences, Agent Skill target selection |
| `icon-appearance`, `large-icon`, `icon-library` | Existing icon targets, native appearance editor, large-icon configuration and local icon-library operations |
| `themes`, `theme` | Native theme library, effective appearance bindings, saved themes and local import/export |
| `calendar`, `calendar-event`, `calendar-series` | Existing calendar store, single events, series and occurrence identities |

For a single-instance Lua package, `settings.catalog` also lists a `widget` target
with `scope` set to `instance` when its shared page is registered. Use the returned
ID for shared fields or pass it as `widgetId` to `settings.open` to open the
registered page directly. Placement IDs expose only their own settings. The System
Monitor display modes moved from `general.statusBar` and its monitor overrides
to this shared target. Inspect the target catalog for each metric's allowed
string values. For example, `cpuReadoutMode` controls the first display,
`cpuReadoutMode_last` the last and `cpuReadoutMode_other` all intermediate
displays on the status bar. Dock settings are independent and use the same
keys with a `dock_` prefix, e.g. `dock_cpuReadoutMode_last`. On secondary
roles `follow` inherits the first display of the same bar. Neither bar
requires Advanced Features for these settings.
Changing a mode never adds a placement. The general status-bar visibility
switches still operate on the corresponding status-bar placements.

The Calendar settings page accepts a CalDAV HTTPS server, username, and
device password for a read-only subscription. It adds HTTPS to addresses entered
without a scheme. The Feishu and Lark Calendar section supports device
authorization from the interactive settings UI. On first connection, the user
confirms the app and grants calendar and task access. The personal calendar is
selected initially. Users can change the selection and switch the account
through a new authorization. Disconnecting clears the user session while
retaining the protected app registration for reconnection.
The connected account determines the service region. Creating a remote event requires
a selected writable calendar. Uploading a local event keeps it on the device
and binds it to the destination after the remote write succeeds. For an
existing recurring event, upload applies to the whole series. Changes and
cancellations are matched by the original occurrence date. Editing a single
unbound occurrence does not upload it as a separate event.
The same connection can list event invitees, invite them by email, remove
invitees and send an RSVP. The task section appears when the account grants the
required task scopes. It lists assigned tasks and authorized task lists, and
supports creating, editing, completing, reopening and deleting tasks and
subtasks.
| `fonts` | Installed font choices, requested versus applied font, managed font import and explicit restart |
| `runtime-services` | Window-support authorization state, Steam advanced-feature verification and runtime/debug flags |

The `agent-skills` target keeps installation IDs and selection bits stable.
Grok Build uses `cursor` (bit 3) and the existing `~/.cursor/skills` directory.
Antigravity uses `gemini-cli` (bit 5) and installs under
`~/.gemini/config/skills` for its desktop and terminal clients. If a managed
copy is still installed under `~/.gemini/skills`, applying the checked
Antigravity target installs the chosen edition and then removes that old copy.

With `nativeWidgetGrid:1`, `pages.nativePages` lists connected Windows display
roles with native widgets, including temporarily overflowing cards. Role 1 is
Windows primary. Other roles follow left edge, then top edge. The display name
is descriptive only. Use the returned ID with `page` to analyze and set a grid
or update columns and rows. Each axis ranges from 1 to its reported maximum.
Reset both keys together to use the original Explorer pitch and legacy
`personalization.nativeWidgetScale` (now read-only). This changes size units
and preserves free positioning. Cards that no longer fit remain in tray
overflow. Native roles cannot be renamed, removed or included in page ordering.

The `add` action on the `pages` target initializes an appended page with the current page's
grid on the paging monitor. When those dimensions are unavailable, the host uses Explorer's
icon spacing and the destination monitor's work area and DPI, with Windows icon and title
metrics supplying an estimate if Explorer is unavailable.

Query a concrete target's catalog before editing. Native availability and
read-only state remain authoritative: for example, a compatible Steam bridge
and actual unlock state still control positive large-icon actions, while
restoring ordinary icons remains available. Merely listing a target kind does
not mean that every instance or action is available in the current runtime.
Settings UI visibility is reported separately from actual service availability.
Package publication, arbitrary installation workflows, external programs and
system dialogs are not generic settings fields; only cataloged operations are
supported, and unsupported actions fail explicitly.

Controller catalogs use named nested field descriptors with `type`, `default`,
`readOnly`, numeric ranges or explicit enum values. Numeric material values use
stored units (for example, opacity 0..1), not UI percentages. Collections are
bounded, unknown keys and wrong types are rejected, and 64-bit model integers
use decimal strings when needed to retain exact values. Target services may
add their own schema, visibility, enablement and validation information.

All three hidden taskbar modes enable Windows auto-hide globally and retry
a sustained loss while SnowDesktop is running. Closing SnowDesktop leaves
the Windows preference in place. Set both Dock fields `systemTaskbarAutoHide`
and `suppressSystemTaskbar` to false to select Always show. Suppression
implies auto-hide and adds per-display hiding. Its scope follows the Dock
unless `suppressSystemTaskbarAllMonitors` is true. The Taskbar settings page
reports whether Explorer applied the selected mode and provides a retry.
`personalization.contextMenuStyle` keeps stable stored IDs independently of UI
order: 0 is Win11 opaque following system light/dark (the legacy compatible-follow
selection), 1/2 are Win11 light/dark, 3/4 are Win11 opaque light/dark, 5/6 are Win10
light/dark, 7 is Win11 following system light/dark, and 8 is Win10 following system
light/dark. New profiles default to 8 on Windows 10 and 7 on Windows 11. Existing
profiles with an unversioned follow value migrate to 7 on Windows 11 and 0 on
Windows 10, retaining their previous material. Saved appearance files include
`contextMenuStyleVersion:1`, so a new explicit opaque-follow choice remains 0
on reload. Read the advertised enum before writing new values to an older host;
protocol v1 and Lua API versions are unchanged.
An internal/retired field or a system-owned projection can be readable while
remaining read-only. `general.autoStartEnabled` is a Windows-owned projection:
use `set-auto-start` on `general` or `global`, with `arguments:{enabled:boolean}`.
`general.autoStartPriority` reports the priority of the enabled shared Windows
logon task. `-1` means the task is disabled or the priority is unavailable. Use
`set-auto-start-priority` with `arguments:{priority:number}` and one of `7` (Low),
`1` (High), or `0` (Realtime). Changes apply at the next logon launch and follow
the shared task when you switch the deployment that starts at logon. The update
keeps the registered run account, command, and trigger. Windows checks task write
access and may ask for administrator approval. If an elevated update is denied by
an existing task's permissions, SnowDesktop can recreate its task for the same
account with an explicit access list. Realtime can reduce system responsiveness.
`desktop.dockEnabled` mirrors the shared switch; edit `general.dockEnabled`.
Font selection must exist in the installed choices and takes effect after
restart; the font target distinguishes the requested and currently applied font.

Always obtain the current opaque string `revision` immediately before any
mutation, then supply it as `ifRevision`. A settings generation or relevant
value change returns `stale_settings`. An active private pointer/drag/menu or
uncommitted settings draft returns `busy`; direct access does not overwrite the
draft or navigate the user's settings window. For example:

```json
{"method":"settings.get","params":{"target":{"kind":"personalization"}}}
{"method":"settings.update","params":{"target":{"kind":"personalization"},"ifRevision":"<current revision>","changes":{"scrollableTitleBarOnTop":true}}}
{"method":"settings.reset","params":{"target":{"kind":"personalization"},"ifRevision":"<new revision>","keys":["scrollableTitleBarOnTop"]}}
```

Controller patches are fully decoded and checked before changing a domain.
Object patches merge named fields; arrays/maps replace their complete value.
Reset keys are dot-separated field paths. Omitting reset keys restores all
resettable fields and preserves read-only projections. Host preview, commit and
existing persistence services then run. Multiple domain files are not an atomic
storage transaction: a failed result reports `completedDomains`, `failedDomains`
and `persistence:"incomplete"`; query the target before retrying. Successful
file persistence does not assert that asynchronous Windows operations have
completed. Font changes and some environment operations report restart effects.

Lua instance `settings.update` accepts one declared key at a time in `changes`,
as advertised by `updateLimit:1`; it does not promise a multi-setting atomic
transaction that the existing service cannot provide. Use the native atomic
preset operation for declared presets. The catalog lists presets currently
available to the instance. A Lua preset omitted by its visibility condition
also returns `presetNotFound` when applied. Ordinary values are natural JSON;
integers outside JSON's exact range use `{integer:"<decimal>"}`. Whole-instance
reset restores ordinary settings only. Secret text is never included in get or
catalog results; secret write/clear, filesystem handles, references, searches,
appearance preview/apply, preset and preview lifecycle use their explicit
cataloged actions. A picker still follows the normal user-owned selection flow.
`selectTheme` takes `arguments:{themeId}` and selects an available saved/built-in
component theme through the native theme-library transaction; `detachTheme`
accepts empty arguments and preserves the current host appearance. The widget
revision includes theme-library content identity. Selection checks that identity
under the library writer lock and uses the current component service guard;
if library persistence fails after appearance changes, rollback is guarded by
the returned mutation revision. A rollback failure is reported explicitly.

Capability `nativeWidgetSettings:1` adds the `native-widget` target for existing
collections, file categories, folder mappings and collection/file groups. Each
catalog distinguishes the visible owner, active content child and source target,
and lists only applicable writable fields. Read a fresh catalog after changing
the active group tab. `settings.reset` requires explicit applicable `keys` for
this target. Native search is a transient action; collecting files and reordering
group tabs use separately cataloged actions. Placement, member identities and
folder source paths are read-only here; use the existing placement operation
for layout changes. Native configuration applies through the shared host
transaction and reports a persistence failure instead of successful application
when the previous model must be restored.
The optional read-only `placement.nativeDesktop` object describes the independent
Windows desktop placement of the same storage ID. It reports `projected` (currently
shown on that surface), `hidden` (explicitly hidden there), the display-role
`pageId`, `anchorX`, `anchorY` in ten-thousandths of the available travel,
logical `offsetX`, `offsetY` within the anchored group, `columns`, `rows` and
`positionLocked`. The outer grid fields always describe the software desktop.
The lock, `showOnHoverOnly`, `titleBarCollapsed` and `titleBarExpandOnHover` target the
projected placement and are saved independently. Read the catalog again
after switching desktops. Membership, groups and content settings are shared.
Legacy callers must omit `showTitle` and `bottomBarHover` when changing or
resetting a `native-widget` target. Collection bottom-bar behavior comes from
the saved layout and the native creation defaults.
`set-search` takes `{query}`; `reorder-tabs` takes `{order:[existing-child-id,...]}`
containing each current child exactly once; `collect-now` takes `{confirmed:true}`.

The `runtime-services` actions `apply-desktop-style` and `apply-style-animations`
use named `{preset}` arguments. Desktop styles are `native`, `taskbar-dock`,
`island`, `merged`, and `side`; animation presets are `island`, `merged`, and
`side`. Desktop-style arguments may include `dockPosition` (`bottom`, `top`,
`left`, `right`) and `dockAttached`. These override the saved `taskbar-dock`
preferences for that invocation. The action uses `dock.desktopStylePresets.first`.
The layout picker edits the island Dock display mode and the taskbar-dock
position and attachment for the role selected beside Apply layout. From the
secondary bar menu, applying to all monitors uses the saved `first`, `last`
and, if present, `other` options together. This leaves Windows taskbar
settings unchanged. Editing preset options saves future choices without changing
the live bars. Independent role edits require unlocked monitor settings. Each role saves
the Dock options in `companion`, `island`, `merged` and `side`, and separate
status bar options in `islandStatus` and `sideStatus`. The interface maps the
existing flags to three display modes. With `showOnlyWhenSummoned` off,
`reserveScreenSpace` selects always visible (on) or visible on the desktop
behind apps (off). Summon-only mode overrides both space reservation and
desktop avoidance without clearing the saved desktop preference. Merged
and side layouts reserve space by default, as do both independent status
bars. A merged bar follows the effective Dock mode and app exceptions.
Applying a layout does not implicitly apply its recommended animation preset.
`confirmed` is optional and defaults to false; the existing controller requires
it only when a selected desktop style would disable the currently enabled Dock.
Animation presets do not add a confirmation step. These actions flush the
controller's pending native commit and report failures.

Page grid changes expose native impact. A change requiring confirmation fails
with `confirmation_required`; use the explicit confirmed `set-grid` action.
Environment switch/enable/clear, page/calendar deletion, package permission
grants, system authorization and diagnostic crash actions carry confirmation
in their named `arguments` where required by that target's contract. Font
restart is a separate explicit action and accepts empty arguments. Native UAC, Steam
ownership and permission checks remain in their existing owner. Acceptance is
reported separately from completed authorization, restart or background work;
poll the relevant current target state. Direct semantic settings do not grant a
second input device or alter the OS cursor.

The Windows named pipe is
`\\.\pipe\SnowDesktop.Control.v1.<sessionId>.<userSid>`.
Resolve `sessionId` and `userSid` from the caller's Windows process token.
Only a client with the same user SID, session and integrity level is accepted.
Remote pipe clients are rejected. The endpoint does not invoke an elevated
helper or provide arbitrary program execution or file-operation verbs.

Each connection carries one request and one response:

1. Send an unsigned 32-bit little-endian byte length, then that many UTF-8 JSON
   bytes. Maximum payload is 1 MiB; the JSON must not include a BOM.
2. Read the same framing for the JSON-RPC response.
3. Send one acknowledgement byte after consuming the complete response, then
   close the connection. This prevents pipe disconnection from discarding an
   unread buffered response. The acknowledgement value is reserved; use `6`.

Use identification-level security quality of service when opening a pipe.
Before sending requests to an independently discovered endpoint, verify the
server process identity and installed SnowDesktop binary; a pipe name alone
does not authenticate a server to its client.

The host processes one connection at a time. Idle/incomplete reads, writes and
queued UI requests have five-second deadlines. A queued request that expires
does not execute later. A disconnect or timeout after execution starts can have
an unknown outcome: query the state before retrying, especially a layout edit.
There is no automatic retry or exactly-once guarantee across connections.

## Requests and results

```json
{"jsonrpc":"2.0","id":"discover-1","method":"api.describe","params":{}}
```

`id` is a string of at most 128 bytes or an integer in the exact JSON safe-integer
range. Notifications and batches are not supported. Parameters are named JSON
objects; unknown fields are rejected. JSON-RPC replies contain either `result`
or `error`; domain failures carry a stable string at `error.data.code`.

`api.describe` returns `protocolVersion`, frame limits and supported operations.
A method entry may specify `resultSchema`, a key in the discovery response's
`resultSchemas` object. Read the schema's English `description` annotations
for field meaning, units and scope. Keep descriptions in sync when changing
these results or adding a new publicly described field.
This registry is the discovery source for later adapters. After the first public release, v1 changes may add
methods or optional result fields; existing meanings remain stable. Incompatible
changes require a new protocol major version and endpoint name. This API version
is independent of the Lua component `apiVersion`.

| Method | Parameters | Behavior |
| --- | --- | --- |
| `api.describe` | `{}` | Protocol and method discovery |
| `app.getState` | `{}` | Host PID, locale, desktop visibility, popup/navigation state and animation flags |
| `desktop.getLayout` | `{}` | Desktop grid page geometry, widget instances and `layoutRevision` |
| `desktop.inspect` | `{}` | Editable layout revision, current desktop items and collection membership, and creatable component types |
| `desktop.previewEdits` | `{ifLayoutRevision,addWidgets?,moveWidgets?,setCollections?,moveIcons?}` | Validate all requested changes and return placements and collection capacity. `moveWidgets` requires a desktop placement, which includes widgets with a retained status bar shortcut. |
| `desktop.applyEdits` | Same as `desktop.previewEdits` | Revalidate and apply the plan on the desktop thread, then queue layout persistence |
| `widgets.list` | `{}` | Same layout snapshot, including widget IDs and placement |
| `widgets.get` | `{id}` | One widget and the current layout revision |
| `widgets.agentActions` | `{id}` | English descriptions and argument types of actions declared by the loaded Lua instance |
| `widgets.invokeAgentAction` | `{id,action,arguments?}` | Validate the named action and arguments, then deliver an untrusted `agent.action` event to that instance |
| `widgets.place` | `{id,pageId,column,row,columns,rows,ifLayoutRevision}` | Move or resize a desktop component using the existing displacement rules. Bar-only components have no desktop placement. |
| `widgets.open` | `{id}` | Open a visible storage widget's popup. With nativeStorageWidgets:1 this includes cards projected on the Windows desktop. Hidden and overflow cards have no popup anchor. |
| `widgets.close` | `{}` | Request closing the current storage popup |
| `navigation.open` | `{}` | Open Quick Navigation |
| `navigation.close` | `{}` | Close Quick Navigation |
| `settings.open` | `{page?,activate?}` or `{widgetId,activate?}` | Open an allowed settings page or an existing widget's settings in the background by default |
| `dock.show` | `{}` | Request revealing the floating Dock using existing policy |
| `dock.hide` | `{}` | Close floating Dock presentations; does not disable the persistent Dock |

`desktop.previewEdits` validates the proposed `moveIcons` cells. The `icons`
in a successful `desktop.applyEdits` response report the resulting desktop
cells after layout. When Auto Arrange is enabled, its active sort mode can
change those cells as part of the same edit.

Page removal is temporarily unavailable while a pending file drop targets
that page. After the drop settles, read the current page list and repeat
`analyze-removal` before requesting `remove`.

`widgetAgentActions:1` advertises the Lua discovery and invocation methods.
The instance must already be loaded in the live desktop. Invocation validates
the declaration again and delivers the event on the widget runtime's owning
thread under its existing execution limits. A `delivered` reply acknowledges
successful callback execution. The callback may finish its work
asynchronously. Existing package permissions and trusted-gesture checks remain
in effect.

Layout widget `memberCount` is the length of `memberIds`, the list of child
widget instances. Count rows with `type: "lua"` for Lua instances, including
those belonging to a stack. Use `desktop.inspect` for ordered collection
shortcut and file keys, including members outside the visible viewport.

Settings `page` values are `general`, `desktop`, `widgets`, `backup-and-data`,
`about`, `dock`, `taskbar`, `quick-navigation`, `theme-manager`, `status-bar`,
`appearance-widgets`, `appearance-desktop-icons`,
`appearance-icon-beautification`, `widget-behavior`, and
`animation-performance`. They follow the existing `SettingsPageKey` contract. Omitted
`page` opens General. Debug/developer and direct advanced-function routes are
not exposed by this method. Existing feature availability checks still apply.

UI actions return `status: "accepted"`: this acknowledges the request, not the
completion of an animation or a successful screen recording. Poll
`app.getState` with a bounded deadline to observe presentation readiness and
popup/navigation animation completion. `dock.show` remains subject to the
existing fullscreen and display policies. During Explorer recovery, `dock.show`
returns `busy`. Retry after the desktop has recovered. Earlier hosts may
acknowledge the request while the Dock is still suppressed.

Layout placement returns `status: "applied"`, the resulting layout and
`persistence: "queued"`. This is an in-memory result; asynchronous persistence
has not been acknowledged as durable. The operation may displace loose desktop
items according to normal rules. A collision with another widget is rejected.
Coordinates and spans are integral grid cells, not screen pixels.

Always obtain the current `layoutRevision` immediately before a placement and
send it as `ifLayoutRevision`. It is an opaque content identity, not a numeric
counter. Manual changes to relevant page/widget/item placement invalidate old
requests with `stale_layout`. The identity is not a security token. Grouped
children cannot be placed independently. Live drags and context menus reject
UI changes with `busy`.
Close storage popups and Quick Navigation before changing widget placement.

`desktopBatchEdits:1` adds the batch workflow described in
[Desktop editing](../../../widgets/snowdesktop-control/references/desktop-editing.md).
Legacy callers must omit `showTitle` and `titleOnHover` from `addWidgets` and
`setCollections` entries. The desktop inventory omits both flags.
Use the revision returned by `desktop.inspect` for both batch methods. Preview
and apply share the same request schema and occupancy rules. All validation is
completed before the host replaces the layout model. The response lists
positions, new widget IDs, and collection visibility. Layout persistence stays
asynchronous. The existing `desktop.getLayout` and `widgets.place` contracts and
protocol version remain compatible.

`desktopNativeComponents:1` extends the same batch request with
`setGroups`, allowing desktop collection and file groups to receive ordered
tabs, transfer existing children, and include new children in the same
transaction. Use `moveWidgets` to release a child to a desktop cell. A new
folder mapping can use `folderPath` for an absolute directory selected by the
user. Preview and apply return group references and their children, and
`desktop.inspect` includes the active child and mapping source when present.

`native-widget` state reports a Folder Mapping source in `sourceFolderPath`.
Windows Library mappings report a Shell parsing address for the library
definition. Resolve its locations with the Windows Shell library API before
passing a location to filesystem operations. Directory mappings report an
absolute filesystem path.

`desktopComponentCatalog:1` adds `desktop.inspect.componentCatalog` for native
storage types. Each entry describes the purpose, supported presentations,
minimum expanded and compact spans, and applicable controls. Read concrete
`native-widget` catalogs for live actions and category IDs. Batch `addWidgets`
accepts `singleCellIconMode` on a standalone 1×1 component on the software desktop,
`showSearchBox` on searchable native component types and `showFileCategories`
on a Desktop Files or Folder Mapping source. `desktop.inspect.widgets`
reports the applicable presentation and visibility flags. A collection icon's
preview reports its items behind the entrance under `hidden`.

Use `settings.search` to discover the `runtime-services` desktop style and
recommended Dock motion actions. Its catalog describes preset effects on the
Dock, status bar, Windows taskbar and reserved space. `dock.windowEffect`
offers the separate Dock minimize and restore transition.

The data cleanup worker retains finished `Automation/Captures` and
`Automation/Demos` outputs for 30 days and incomplete runs for 7 days after the
most recent write. Collection is confined to recognized UUID runs with known
output files. Full application-data backups omit Automation output. Export
captures and demos to a separate location for long-term retention.

## Execution and lifetime

Pipe I/O runs on a worker; all host operations execute on the owning UI thread.
The endpoint starts after host service initialization and stops before settings,
widgets and windows are torn down. Preview-export processes do not start it.
Failure to acquire the endpoint is logged without disabling the desktop.

The endpoint provides live discovery/operations plus isolated native render
exports. Fixture data and virtual clocks belong to the private renderer; they
do not replace the live user profile. Component removal, external application control and package publication remain
outside this endpoint's
current contract.

### Lua widget stacks

Desktop widget snapshots identify host-owned stacks with `type: "luaStack"`,
`activeMemberId`, ordered `memberIds` and `memberCount`. The desktop stack may
contain one storage member alongside its Lua members. A native storage member
uses its original storage ID, including when it has a bound Lua renderer. A Lua
storage renderer awaiting a binding uses its Lua instance ID. Resolve each member
ID through the widget snapshot to determine its type and settings target.
`grouped: true` marks membership. Only the displayed member owns desktop input.
An eligible item drag can temporarily display storage while `activeMemberId`
continues to report the saved selection. Mixed stacks are desktop surfaces.
The native storage member retains its existing item and storage contracts.
The control protocol and Lua API versions are unchanged. Layout files persist
`luaStack`, `childWidgets` and `activeCategory`. Round-trip editing of a mixed
stack requires a host that supports storage members.
