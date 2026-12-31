# Implement a widget

Use the [target tools](../SKILL.md#use-the-bundled-tools). Choose the relevant section. Look up exact fields in the manifest directory and callable behavior in the API directory.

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

Continue with the [checks for the changed behavior](validation-and-packaging.md).
