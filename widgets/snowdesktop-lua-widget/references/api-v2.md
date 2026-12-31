# Implement a widget

Use the [target tools](../SKILL.md#use-the-bundled-tools). Choose the relevant section. Look up exact fields in the manifest directory and callable behavior in the API directory.

## Choose a form and an entry point

For a new design first establish the goal, the place users will look and the action they need most. Inspect the target's [directory](../SKILL.md#look-up-only-what-you-need). When available, start with

```powershell
& $SnowWidget docs guide/placements guide/adding
```

- Trace how a user discovers the package, chooses a starting state, adds it to the intended location and can find it again. A secondary surface needs a reachable opener and a return path.
- For additional views or actions read `guide/surfaces`. For multiple placements or settings read `guide/instances`. Decide whether adding another display should reuse the data or create a separate copy. Confirm consequential choices with the user.
- Check `guide/data` and the relevant topics or tasks before promising live information or actions. Identify what works offline, what needs access and what users see before granting it. Look up each selected declaration. On older builds use the descriptor and manifest directory to trace the same decisions.

## Start or update a package

```powershell
& $SnowWidget docs --list manifest
& $SnowWidget docs command/locales command/inspect
```

For a new package choose an unused directory and run the scaffold from this Skill. Use the target's language list to plan translations. Replace the sample text and check that the chosen version pair and required features work on the oldest intended host.

```powershell
& (Join-Path $SkillRoot 'scripts/init_widget.ps1') -Destination $Widget -Slug $Slug -Name $Name -Author $Author -HostExecutable $HostExe
```

For an update inspect the existing manifest, entry point, declared resources, tests and last released package. Keep package identity, saved data and settings intact. Separate a package release from a change in the storage format. For a migration, test a real prior data shape and a second load of the migrated state.

Keep modules and licensed assets inside the package. Use literal localization keys, an English fallback and real translations with the same keys across declared languages. Check variable substitution, long text and missing data.

## Select capabilities and assign work

```powershell
& $SnowWidget docs widget.define type/SnowWidgetDefinition
& $SnowWidget docs manifest/requiredFeatures manifest/optionalFeatures
```

- Trace an input from its source through the instance model to each visible surface. For an unknown operation search for its subject, inspect the matching topic, task or function and follow the returned type links. Check prerequisites, permission, preview behavior and failure cases.
- Decide what must work for the package to activate. Guard optional behavior and exercise the fallback. Compare the same-version early build if support changed between builds. Release the supporting host before a package that depends on it.
- Initialize owned resources and subscriptions once. Keep rendering repeatable. Update the model on events and request only the affected redraw. Release handles, timers and listeners when their owner goes away.
- Distinguish an initial wait, a genuine empty result, stale data and a failure. Keep the last valid sample with its age when useful. Reject results from superseded requests and avoid duplicating subscriptions on resize or reopen.
- Separate durable settings, per-instance state and shared work. Include all inputs that affect the result in a shared cache key. Preserve unrelated placements and user edits when applying results.
- Request the least access needed. Check user consent and the exact target before a write. Handle denial, cancellation and partial completion explicitly. For external helpers inspect the target declaration, binary identity and consent requirements first. Never silently replace a denied operation with another way to access the resource.

## Populate the catalog preview

Read `guide/previews` when available and `& $SnowWidget docs manifest/previewData manifest/creationPresets command/preview`. Inspect how the widget actually reads, decodes and localizes its data before choosing sample values.

1. Make the add screen useful before configuration. Explain the benefit and any setup requirement briefly. Use deterministic, fictional content that demonstrates the main reading or action. Never export private history, local paths, credentials or live account data into a package.
2. Supply samples in the format the real reader accepts. Keep related values consistent, including units, timestamps and totals. Check translated fallbacks. If the component reads a live service, verify how its preview path receives data. A stored sample has no effect on code that never reads it.
3. Offer distinct starting choices only where useful. For each, check the name, content, size and settings it promises. Keep sample data isolated. Configure actual starting preferences through the target's creation contract.
4. [Render the selected states](visual-authoring.md). Inspect the host's add screen where available. Compare its choices with the newly added instance, then reopen it. Expect a real empty or setup state when appropriate. Confirm sample content has not leaked into user data. Test a no-data or denied path separately from the promotional image.

Continue with the [checks for the changed behavior](validation-and-packaging.md).
