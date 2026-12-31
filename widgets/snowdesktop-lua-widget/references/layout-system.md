# Layout and sizing

Read the current surface bounds and semantic metrics in its own callback.
Derive the usable content area after padding, fixed controls and gaps.
Reserve room for required actions, then let variable text and lists use the
remaining space. Give scrolling to the container that owns the overflow.
Keep keyboard navigation and visible control order consistent.

Query the target with `docs node/<name>` and `docs property/<name>` before
using constraints or scroll options. Measure text with the font and locale
used for rendering. Recompute bounds when the surface, scale, content or
language changes. For materials, themes, glyphs and preview capture, see
[visual authoring](visual-authoring.md).

## Status bar and Dock widgets

Use `widget.hasFeature("widget.bar")` before declaring bar surfaces. Continue
to provide the desktop `render` or `view` for older hosts.

- **Status bar.** Use a `glyph` as the bar content for a compact icon. Users
  can order it among the leading native buttons or in the trailing icon
  sequence. Provide `render` to draw custom
  foreground content. The host lets the user sort that entry among monitoring
  items and draws the bar material. For either kind, choose `shortcut` to keep
  the desktop card or `placement` to move the instance onto the bar. With
  `widget.statusBar.modeChoice`, set `mode="both"` to let users decide when
  dropping the card onto the bar. Direct creation uses a shortcut. Reordering
  and restoring a layout preserve the user's choice. Icons use
  the host's native button size. Give a clicked panel its own `panel` callback
  and layout. For a readout that needs no panel, probe `widget.statusBar.optionalPanel`
  before registering an entry without `panel`.
- **Dock.** The default `mode="placement"` moves the widget. With
  `widget.dock.modeChoice`, set `dock.mode="both"` to offer Move or Map when
  dropping a desktop card into a Dock slot. A shortcut shares the desktop
  instance and can be dragged off without moving the card. Direct creation
  adds only a Dock entry. Mapped entries can join Dock stacks. Returning a
  stack removes its mappings in place and places only its Dock-only members
  on the desktop. Returning one member leaves the others in the Dock.
  Use `context.orientation` to select the main axis. A horizontal
  Dock has limited height and grows in width. A vertical Dock has limited
  width and grows in height. In `dock.size`, measure in logical pixels and invalidate
  the surface when the data that controls its length changes. In
  `dock.render`, use the given local `layout.width()` and `layout.height()`
  for drawing and pointer hit regions. Use consistent size decisions in the
  two callbacks. Fit controls and text to the cross-axis thickness and place
  optional content along the main axis.
- **Visibility.** Multiple screens show the same instance model. Persist
  instance preferences in storage and handle presentation-only measurements
  inside each callback. The host manages bar positions and screen scope.

Assign the same `size` and `render` functions to both declarations when they
share a layout. In both callbacks the host provides the surface, orientation,
and DPI. A status bar is always horizontal. A Dock entry keeps `surface = "dock"`
in the combined bar. The measurement context is square, with both sides equal
to the bar thickness. Return a logical length along the main axis and use the
allocated pixel bounds when drawing. Use `context.surface` for behavior specific
to one surface, such as a compact label on a thin status bar.

The built-in Media Controls uses a single pair of callbacks. It shows a glyph
and track title in a thin status bar. A thicker status bar and a horizontal Dock
use the same artwork, title, and controls layout, with room for two rows when
especially tall. A vertical Dock stacks the controls. The status bar panel uses
its own callback.

This example uses the same functions for both bar declarations. The existing
desktop definition's model supplies `shortLabel` and `label`, and the status
panel displays its own detail text.

```lua
local function barPlan(context, model)
    local vertical = context.orientation == "vertical"
    local size = context.logicalSize
    local thickness = vertical and size.width or size.height
    local compact = context.surface == "statusBar" and thickness < 32
    local label = (compact or vertical) and model.shortLabel or model.label
    local font = math.min(13, thickness * 0.46) * context.dpi.scaleX
    return vertical, label, font, draw.measureText(label, font, 0, true)
end

local function barSize(context, model)
    local vertical, _, _, text = barPlan(context, model)
    local contentLength = vertical and text.height or text.width
    return math.min(180, math.ceil(contentLength / context.dpi.scaleX) + 12)
end

local function renderBar(context, model)
    local _, label, font, text = barPlan(context, model)
    local width = math.max(1, math.min(text.width + 2, layout.width() - 6 * context.dpi.scaleX))
    draw.text((layout.width() - width) / 2, (layout.height() - text.height) / 2,
        label, font, context.theme.mode == "light" and 0x202020 or 0xFFFFFF, width, true, true)
end

local function renderStatusPanel(context, model)
    draw.text(12, 12, model.label, 18,
        context.theme.mode == "light" and 0x202020 or 0xFFFFFF, layout.width() - 24)
end

if widget.hasFeature("widget.bar") then
    definition.statusBar = { size = barSize, render = renderBar, panel = renderStatusPanel }
    definition.dock = { size = barSize, render = renderBar }
end
```

Use the matching host and author tool to compare these allocations. The
`status-bar` preview shows the package's glyph or custom foreground. Use
`status-panel` for the independent panel.

```powershell
& $SnowWidget preview $Widget $StatusPng --surface status-bar --bar-thickness 28
& $SnowWidget preview $Widget $TallStatusPng --surface status-bar --bar-thickness 56
& $SnowWidget preview $Widget $PanelPng --surface status-panel
& $SnowWidget preview $Widget $ShortDockPng --surface dock-horizontal --bar-thickness 36
& $SnowWidget preview $Widget $TallDockPng --surface dock-horizontal --bar-thickness 56
& $SnowWidget preview $Widget $VerticalDockPng --surface dock-vertical --bar-thickness 48
```

## Layout acceptance

Select the cases affected by the change; do not run a Cartesian product of
unrelated states. Review every changed surface at its own bounds and metrics.

| Case | Observable result |
| --- | --- |
| Short/empty list and representative long name | Text has deliberate insets; empty state offers a useful next step; commands remain visible |
| Overflowing list | Last item is reachable; track does not obscure content; wheel and thumb work at the actual edge |
| Same-aspect visual sizes | All visible geometry scales uniformly; the complete composition remains centered |
| Information widths / taller desktop spans | Width does not change row or font scale; additional room primarily reveals content |
| Tool opened from small and large desktop spans | Popup controls retain the same baseline scale |
| Popup constrained by work area or larger text | Uses actual bounds; positive scroll content; fixed regions or whole-form fallback keep required actions reachable |
| Relevant locale/text scale and applicable async states | Grouping, line budgets, focus order and actions survive the content change |

Report a violation with its surface, file/location, failed expectation and
rendered or runtime evidence. A parser/lint pass cannot establish spacing,
readability or pointer behavior. A routed offscreen callback can establish
content parsing/layout only when bounds, metrics and theme match; it cannot
establish native popup placement, focus or gutter hit testing. Follow
[visual-authoring.md](visual-authoring.md#real-preview-contract) for rendering
and the applicable repository/runtime rules for interaction acceptance.
