# Steam Workshop publishing

Choose the narrowest operation covering the request. For a bound item's tags alone use Workshop Manager. For a first publication, package update or listing change through the package workflow, use the matching Bridge. Obtain authorization for the exact proposed changes before any remote write.

## Offer the right next step

At development handoff check the local toolchain using the [read-only queries](#check-local-support) below. Check `guide/workshop` if present. Resolve project identity from the intended source, active data directory and Workshop Manager binding where available. Respect access boundaries. Never assume an unbound copy is unpublished. If the check fails, report the limitation and finish the local handoff.

- **First upload** — For a new, unpublished widget with a supported toolchain and successful package checks, tell the user you can prepare and submit it to Steam Workshop after review. Ask whether to prepare the first publication.
- **Update** — For a confirmed existing item with changed content or listing, offer to update that item. Mention what changed and any remaining version or upgrade check. Preserve its identity. Skip the reminder if nothing publishable changed.
- **Uncertain or blocked** — If the item, account, build support or readiness is unclear, state exactly what is known and what remains to verify. A capable Bridge cannot prove account access. Avoid promising a direct upload on unsupported builds.

An offer grants no permission. Do not create a binding, stage a plan or write to Steam just to issue a reminder. For a requested publication proceed to image review and planning. If the user already requested an update, continue that workflow without asking again whether to start.

## Prepare the cover and gallery

Query `& $SnowWidget docs manifest/preview manifest/previewGallery command/preview command/validate`. Check the target's image requirements and [render actual output](visual-authoring.md#prepare-public-images) with [safe samples](api-v2.md#populate-the-catalog-preview). Keep source material and trial exports outside the widget.

1. Use a recognizable primary state at the real proportions. Preserve the complete silhouette and control edges against a clean, licensed background. Inspect the result at thumbnail and native size for legibility, crop, contrast and unintended borders.
2. Review the cover and the ordered gallery together at thumbnail size. Follow the cover with the most useful different state, then show alternate placements and controls. Show bar popups with their opening item so readers can tell where to find them. Include a section of the main Dock. Compare separate and joined islands and choose complementary views for the gallery. Remove near-duplicates, private data, debugging overlays and features the package cannot demonstrate.
3. Validate the final referenced files and compare ordered images with the intended listing. On an update inspect existing ownership and image policy before choosing to preserve, replace or remove images. Confirm the plan matches that choice.

## Update tags on a bound item

Verify the project and item identity. Read its current Steam tags in Workshop Manager. Consult the live [Workshop filters](https://steamcommunity.com/workshop/browse/?appid=5080330) for tag names. Show the complete replacement list, explicitly noting any removal or clearing. Publish only the approved list and read it back. Leave the package untouched. For an unbound project prepare the local tags for the eventual creation plan.

## Check local support

Resolve the Bridge from the [same installation](../SKILL.md#use-the-bundled-tools). Read current syntax and configuration before choosing options.

```powershell
$SteamBridge = $tools.SteamBridge
if (-not $SteamBridge) { throw 'No matching Steam Bridge in this installation.' }
& $SteamBridge --help | Select-String 'workshop component-'
$configText = & $SteamBridge configuration
if ($LASTEXITCODE) { throw 'Cannot confirm Workshop support.' }
$BridgeConfig = $configText | ConvertFrom-Json
$BridgeConfig
```

Check successful configuration, Steamworks support, and availability of both component planning and publishing with explicit plan approval. Check gallery support for multiple images. If the matching Bridge, dependencies or required protocols are unavailable, keep local validation separate and report the gap. Never substitute a different tool or bypass approval.

## Plan a package publication

Use the [verified Bridge](#check-local-support) above. Planning stages local package files. Keep the review separate from the remote write.

1. Verify the active data directory and project binding. Match the package UUID and Workshop item to the intended destination. Distinguish creation, content updates and listing-only changes. For released content changes increment the package version and [verify the upgrade](validation-and-packaging.md#deliver-an-installable-archive).
2. Use the planning syntax from Bridge help. Set `$PlanArgs` to an argument array with the exact source and data directory, intended item, previous archive when available, requested visibility and listing policies. Make visibility explicit. Preserve Steam-managed text, images and tags the user did not request to change. For a new item prepare the title, translations and cover.
3. For images, query `& $SnowWidget docs manifest/preview manifest/previewGallery`. Distinguish omission, replacement and clearing. Inspect each image and confirm the order, including the primary cover. Avoid altering unrelated manual uploads.

```powershell
$planText = & $SteamBridge workshop component-plan @PlanArgs
if ($LASTEXITCODE) { throw 'Planning failed. Inspect the Bridge result.' }
$plan = $planText | ConvertFrom-Json
```

## Review and submit

Check the successful local plan against the request. Show the action, target account and item when known, package identity, version and hash, visibility, listing text and translations, images in order, tags, change note, removals and fields that will be preserved. Resolve any uncertainty before submission.

Keep the exact successful plan, argument array and digest. After explicit approval, use the publication syntax returned by the Bridge with those same arguments, that digest and the confirmation matching the reviewed action. On changed inputs, an expired plan or a mismatch, generate and review a new plan. Never automatically approve a replacement.

Read progress through the final result. Keep the returned item ID even after partial failure. Check remote state before retrying to avoid duplicate listings. Report what succeeded and which content or translations remain outstanding. Open the listing only on request.
