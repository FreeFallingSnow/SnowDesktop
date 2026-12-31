# Composition and visual decisions

Use this optional guide when the user wants design help. For current rendering contracts and verification, return to [layout and sizing](../layout-system.md) and [visual verification](../visual-authoring.md).

## Decide what stays visible

Write the shortest question each surface should answer. A media bar might answer “what is playing?”, while an expanded panel lets someone choose an output. Sketch the smallest usable version first. Mark the primary value, the action that must remain reachable and the detail that can move elsewhere.

- **A glanceable instrument** benefits from a strong silhouette and a stable position for the reading. Reserve space for the widest plausible value and its unit. A missing sample should look different from zero.
- **A list or tool** benefits from predictable edges, familiar control heights and a visible next action. Spend extra height on additional useful rows. Spend extra width on descriptions or secondary values.
- **A poster, illustration or chart** can scale as a group. Decide which edges may crop, where an annotation attaches and which internal proportions must survive resizing. Keep essential text and hit regions legible independently of the artwork.

Use the user's intended visual language. Treat the following proportions as sketch choices. Replace them when the content or a supplied reference calls for another rhythm.

## Try a rhythm

Start with the measured height of an ordinary control on this surface. In a sketch with a 28-unit row, try the following relationships.

| Element | Sketch size | Check |
| --- | ---: | --- |
| Caption, body, heading | 10, 12, 14 | Can the value and unit be read together? |
| Related gap, row gap, section gap | 4, 8, 12 | Can grouping survive without separator lines? |
| Compact inset, main inset | 6, 12 | Do text and fixed actions share a deliberate edge? |
| Icon inside a control | 14 | Is the full row still easy to target? |
| Label inset inside a control | 9 | Does the text align with adjacent controls? |

Scale the sketch from the current row. Measure real line heights and glyph ink before committing. A wide typeface or a script with tall marks may need more room. When text expands, first trade away optional metadata or change the grouping. Avoid shrinking every element to rescue one long label.

## Give space a purpose

Draw the outer content edge, viewport, content inset and control inset separately. Add a second enclosing box only if it communicates a meaningful group. Align the visible start of text, including the padding inside the search control. Keep the scrolling viewport wide enough that the last visible action stays clear of its scrollbar.

Try the same form with a short, ordinary and extremely long translation. Keep labels beside inputs while both remain readable. When they compete for width, place the label above its input and allow the body to scroll. Keep the primary action in a stable place. Check that focus can reach every field even when only a single row is visible.

## Make visual states distinguishable

- Reserve the strongest contrast for the main reading or action. Test on both noisy and quiet backgrounds. Inspect a translucent composition against light and dark areas before adding another opaque panel.
- Choose a symbol by meaning. Compare its actual silhouette at final size with similar actions. Pair unusual icons with text or an accessible label. Center visible ink and keep the hit box stable.
- Combine a visual cue with a label, shape or position change for error, selection and disabled states. Keep focus distinct from hover and selection. Preserve channel identity as values change.
- For frequently refreshed data, keep units and decimal alignment steady. Reserve room for a sign, a long duration or an unavailable indicator. Avoid reflowing the whole widget on each sample.
- Preview settings changes with the actual underlying content. Check that cancelling restores the prior picture and that a preset's name explains its visible effect.

Use [worked layouts](layout-patterns.md) for concrete space budgets, orientation changes and overflow decisions.
