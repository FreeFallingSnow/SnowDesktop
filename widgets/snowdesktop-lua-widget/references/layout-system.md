# Layout and sizing

Read the target's sizing rules for the actual surface. A package grid span, an allocated content rectangle and a preview canvas answer different questions.

```powershell
& $SnowWidget docs manifest/defaultSize manifest/minSize manifest/maxSize
& $SnowWidget docs type/SnowWidgetContext
```

## Measure and render

1. Trace the surface from its declaration to the callback that receives its bounds. For a bar check the measurement and drawing phases separately. Query only the relevant declarations, for example `& $SnowWidget docs type/SnowWidgetStatusBar type/SnowWidgetDock`.
2. Resolve the current surface's bounds, units, scale and clipping from the selected entries. Measure with the same locale, font, wrapping and available width used to draw. Apply scaling once.
3. Account for insets, gaps and fixed controls before allocating flexible space. Clamp remaining space at zero. Recompute on size, orientation, scale, language or content changes. Use the same calculation for requested size, painting, hit testing and accessibility.
4. For a declarative tree, look up each uncertain node, property or event by exact ID. Verify which ancestor constrains the viewport and owns overflow. Check scrolling, focus and keyboard traversal after reflow.
5. For a secondary surface, measure again in its own callback. Verify transitions between placements and reopening after a settings change.

## Scrolling lists

For immediate drawing, look up `function/interaction.scrollList` and both linked types. For a declarative tree, check `node/scroll` or the virtual list that already owns scrolling. Keep the viewport at the outer edge of its own list. Apply spacing inside the viewport. Check the visible region against hit testing at both scroll limits. Inspect overlay and reserved space separately. Check thumb visibility during hover, press and drag independently of the bottom bar.

Check an exact fit, just enough overflow to scroll, the last row, and resizing back to a fit. Verify that the thumb and its hit target clear trailing text and buttons. Check horizontal lists and nested panes against their own edges. Never infer thumb placement from an image with no thumb.

## Layout acceptance

Test the default, the smallest supported allocation and the sizes just before and after each change in layout. Vary width and height independently. Include a long translation and the affected orientation or scale. Check for clipping, overlap, stale hit regions, unreachable controls, missing focus and growth beyond the available bounds.

Render the relevant cases through [visual verification](visual-authoring.md). Compare the actual result with the requested design using the same content and allocation. Identify the main reading, shared edges, text and icon placement inside controls and the visible extent of selection. Check input in a live instance. Fix observed discrepancies and repeat the failing case with its nearest working neighbor.
