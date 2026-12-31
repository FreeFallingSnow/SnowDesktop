# Visual verification

```powershell
& $SnowWidget docs command/preview
& $SnowWidget docs --search foreground
```

## Prepare the actual surface

Check the current drawing or view entries for ownership of the background, material, foreground and clip. Use the palette for this surface. Check the intended icon in the actual font and locale, including fallback behavior. Verify resource names, paths and licenses through the manifest and package checks. Keep layout calculations in the [sizing workflow](layout-system.md).

## Real preview contract

Read the target command's accepted options and use a new output path outside the package. Render the actual callback with representative, nonprivate data. Match the requested surface, span, scale and appearance before varying one relevant input at a time. Use the target's preview capabilities for supported alternatives.

Open every returned image at native size. Compare narrower and wider grid cells at the same span. Check how text wraps, what disappears and whether controls stay inside the component. Distinguish the outer wallpaper from usable content space. Use the reported placement when checking a hover target.

For bar widgets, inspect all images returned for the requested surface, including both Dock orientations and standalone and merged status bar layouts. Check the material, glyph alignment, contrast, disabled states and edge clipping. Compare with a content-only render for the same allocation. Use a single image only when isolating a specific case.

Open the panel preview separately. Check the title, close button, inner gutter and first and last controls against the actual panel options. Keep the panel's content area distinct from the wallpaper margin. For panels configured by a live opening action, verify the resulting options in the running host. Fix the defect and re-render the failing case.

If the target cannot reproduce a surface, label any substitute as an approximation. Check focus, routing, live data, permission prompts and actual interactions in the running host. Record the distinction in the result.

## Prepare public images

```powershell
& $SnowWidget docs manifest/preview manifest/previewData manifest/previewGallery
```

Use the real component proportions when changing output canvas size. Remove private content, inspect crops and confirm image order. Copy only approved final assets into the package, update the corresponding paths and [validate the distributable](validation-and-packaging.md).
