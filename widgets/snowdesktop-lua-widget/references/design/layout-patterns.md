# Composition, interaction and visual review

Use the sections that address the current design. Keep [target measurements](../layout-system.md) and [rendering instructions](../visual-authoring.md) tied to the selected build.

## What should draw the eye first?

Look at the resting state briefly. Identify the first readable element, its meaning and the next likely action. If a title, decoration or repeated unit competes with the main information, reduce its emphasis or integrate it with its value. Use weight, size, spacing and contrast together. Let grouping do enough work that secondary boundaries can stay quiet.

**One reading or a comparison.** A single reading can dominate a small surface, with its unit close by. A comparison benefits from repeated anchors and stable digit columns, even when one value is much larger. Try a negative value, a longer label and a missing sample. Check that a genuine zero is still recognizable.

## What changes when space changes?

Start with the content that must survive. Identify the first point where a label, target or relationship breaks. Try moving detail behind a deliberate action, regrouping content, changing orientation or showing fewer complete items. Keep the primary action discoverable. If the available area cannot hold it, change the proposed form or supported size.

**More room at the same aspect ratio.** A graphic may need its silhouette and internal proportions to scale together. A collection may use the extra space to reveal more items. For a dense display, enlarge the reading when additional entries would not help. In wide and tall versions check both excess empty space and crowding at one edge. Preserve a recognizable hierarchy through the transition.

## Which edges and centers matter?

Trace the shared visible edges across the header, body and actions. Then inspect alignment within each control. A centered box can contain an off-center glyph. Compare the visible ink, baseline and surrounding space. Check the complete group's balance and the focal element's position independently. Verify long translations, mixed scripts, fallback icons and large values.

When something feels too large, locate the mismatch first. Compare the window's footprint, the content scale inside it, neighboring controls and internal gaps. Change the layer responsible. Use a matched before and after view to avoid alternating between extremes.

## What does an action affect?

**One action or two.** When a row has a single action, a continuous highlight and target can communicate its extent. With a separate trailing action, make the boundary visible. Check both sides of the boundary and confirm only the intended action fires.

Distinguish hover, keyboard focus, selection, disabled and pending states using shape, text or position as well as color. Preserve a discoverable path without hover. Follow the main action from first use through success, cancellation or failure. Check what persists after reopening and whether focus, selection and scroll return where expected.

## Where does the scrolling region end?

A full-width list stretches to its own container edges. Put the horizontal inset on the rows. For immediate drawing, choose overlay for an uninterrupted card grid, or reserve space beside edge controls. Match clipped row input to the visible content rectangle. Check partially visible rounded targets. For a declarative list, let the scroll node fill its parent and place padding on its child column. Keep any fixed header and footer outside. A side-by-side list ends at its own pane.

Check the visible text inside each row as well as the column bounds. Include the longest localized label, a right-aligned value with a unit and a trailing action. Check an exact fit and one extra row. Both the visible thumb and the area a pointer can drag must stay clear of the action.

## What changes over time?

Check a still frame for silhouette, cropping, contrast over varied backgrounds and the relationship between artwork and legible text. For animation, watch the actual motion, interruption and return to rest. Compare pose, proportions and contact points across frames. For changing data, inspect a transition from an old value to a new one and the unavailable state. Keep stable context in place. Use [performance evidence](../performance-evaluation.md) for cost claims.

## Compare with the agreed direction

Review the reference and a real render at comparable scale and content. Compare the dominant element, occupied area, whitespace, repeated edges, state cues and key action. Separate intentional changes such as theme adaptation from accidental drift. A matching feature list alone cannot demonstrate visual fidelity.

Correct visible discrepancies before presenting the result. After each change repeat the failing view and check the closest layout or state that previously worked. If feedback remains ambiguous, show the precise difference or ask which relationship the user means. Close with the evidence and remaining uncertainty from [delivery checks](../validation-and-packaging.md#finish-development).
