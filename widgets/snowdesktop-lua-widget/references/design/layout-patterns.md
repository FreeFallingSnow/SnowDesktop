# Worked layout examples

These examples describe design choices using ordinary Lua arithmetic and diagrams. Inputs are measured logical lengths. Bind them to the target through the [layout workflow](../layout-system.md). The sample dimensions are illustrative.

## A narrow and a wide note

```text
Wide    [ Today  |  Review tomorrow's agenda      ]
Narrow  [ Today                                  ]
        [ Review tomorrow's agenda               ]
```

Measure the translated caption and a useful fragment of the message. Switching at the first width that fits both removes the need for an arbitrary aspect-ratio breakpoint. If a vertical stack also fails, move the secondary caption out and keep the message.

```lua
local function notePlan(w, h, inset, gap, caption, fragment, line)
    local inner = math.max(0, w - 2 * inset)
    if inner >= caption + gap + fragment then
        return "side", inner - caption - gap
    end
    if h - 2 * inset >= 2 * line + gap and inner >= caption then
        return "stack", inner
    end
    return "message", inner
end
```

Try a caption of 48, a fragment of 88, a gap of 8 and an inset of 12. At a width of 168 the pair fits exactly. At 167 examine whether a second line fits vertically. A longer localized caption changes that boundary naturally.

## A media strip in either orientation

```text
Thin horizontal    [ ◀   ▶   ▶▶ ]
Roomy horizontal   [ ◀   ▶   ▶▶   Track title    ]
Vertical           [ ◀ ]
                   [ ▶ ]
                   [ ▶▶ ]
```

Choose the controls that must stay visible. Lay out along the strip's long axis. A narrow vertical strip can stack controls and move the title to a panel. A thick horizontal strip can add a second line for the artist. Reserve complete hit areas before offering space to the title.

```lua
local function stripPlan(available, button, gap, inset, titleMinimum)
    local controls = 3 * button + 2 * gap
    local inner = math.max(0, available - 2 * inset)
    if inner < controls then return "primary", math.min(button, inner) end
    local room = inner - controls - gap
    if room < titleMinimum then return "controls", controls end
    return "with-title", room
end
```

For a very small allocation expose the primary action and a way to reach the rest. Use a stable preferred length during measurement. Use the actual allocation for the final fit. Try changing titles while the pointer rests over a button.

## A selectable row with a trailing action

```text
[ ✓  Microphone                              ⋯ ]
[    Headphones                              ⋯ ]
```

Reserve the trailing button and its gap first. Give the remaining width to the selection target. Align the two text starts even when a checkmark is absent. Keep the selected band's extent clear of the trailing action. Verify that pressing the menu never also changes the selection.

## A list with a fixed header and footer

```text
[ Search                                     ]
[ First matching item                     ↑  ]
[ Another matching item                   ↓  ]
[                         Cancel       Apply ]
```

For a 240-unit height, reserve 40 for search, 44 for actions and two 8-unit gaps. The viewport gets 140. With 28-unit rows and 4-unit gaps, four complete rows fit. Leave the remainder for a visible hint of the next row or increase the blank space at the end.

```lua
local function listBudget(h, header, footer, gap, row, rowGap)
    local body = math.max(0, h - header - footer - 2 * gap)
    return body, math.floor((body + rowGap) / (row + rowGap))
end
```

If there is no room for a complete row, compact the surrounding controls or let the entire form scroll. Keep a single scroll owner for that region. Try an empty list, one more item than fits and a focused item at the end.

## A settings form in a short popup

Start with a search control, grouped fields and a save action. Measure the longest label and the minimum usable input width. Place labels above inputs once two columns fail. Keep help text with its field. When validation adds a line, scroll the focused input and its error into view together.

Try cancelling after editing a hidden field, reopening the form and changing language while a row has focus. A stable field identity makes it possible to return to the same item after reflow.
