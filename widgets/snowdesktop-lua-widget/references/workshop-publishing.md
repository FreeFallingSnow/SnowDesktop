# Steam Workshop publishing

Choose the narrowest operation covering the request. For a bound item's tags alone use Workshop Manager. For a first publication, package update or listing change through the package workflow, use the matching Bridge. Obtain authorization for the exact proposed changes before any remote write.

## Update tags on a bound item

Verify the project and item identity. Read its current Steam tags in Workshop Manager. Consult the live [Workshop filters](https://steamcommunity.com/workshop/browse/?appid=5080330) for tag names. Show the complete replacement list, explicitly noting any removal or clearing. Publish only the approved list and read it back. Leave the package untouched. For an unbound project prepare the local tags for the eventual creation plan.

## Plan a package publication

Resolve the Bridge from the [same installation](../SKILL.md#use-the-bundled-tools). Read current syntax and configuration before choosing options.

```powershell
$SteamBridge = $tools.SteamBridge
if (-not $SteamBridge) { throw 'No matching Steam Bridge in this installation.' }
& $SteamBridge --help | Select-String 'workshop component-'
$BridgeConfig = & $SteamBridge configuration | ConvertFrom-Json
$BridgeConfig
```

Check successful configuration, Steamworks support, component planning and explicit plan approval. Check gallery support for multiple images. If the matching Bridge, dependencies or required protocols are unavailable, keep local validation separate and report the gap. Never substitute a different tool or bypass approval.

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
