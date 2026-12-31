# Validation and packaging

Use the [resolved tool](../SKILL.md#use-the-bundled-tools). Choose checks by the requested outcome. The commands below look up current syntax. Run the applicable checks on the actual source or archive and inspect their results. Keep logs, captures and output archives outside the source directory.

## Check the change

```powershell
& $SnowWidget docs command/lint command/permissions command/test
```

- For a review, inspect the source and existing evidence before running targeted checks.
- After editing source or manifest, lint the package. Follow warnings to their cause. Review declared access against guarded operations and exercise existing tests for affected logic.
- For a new widget or a visual change, [render and inspect](visual-authoring.md) the affected states, including [layout boundaries](layout-system.md#layout-acceptance). Confirm translated content against the target language catalog.
- For behavior depending on the desktop, observe the loaded development instance. For a performance claim, use the [measurement workflow](performance-evaluation.md).

## Deliver an installable archive

```powershell
& $SnowWidget docs command/validate command/quality command/pack command/verify-install
```

1. Check identity, release version, features, permissions, localization, resources, licenses and the final cover. Run the distribution quality check. Resolve reported errors and warnings.
2. Build from the intended source directory or verify the exact archive already supplied. Use the matching host and a fresh destination. Preserve the established package and user data.
3. For an update, supply the actual previous release to the installation check. Verify both fresh installation and upgrade. Confirm saved data survives the transition. Report a missing predecessor as an untested upgrade.
4. Identify the verified artifact and checks performed. For a Workshop request continue to [publication review](workshop-publishing.md#plan-a-package-publication).

## Observe the running desktop

Use the separate `snowdesktop-control` Skill and query that host's control catalog. Confirm the active data directory, profile and instance. Read the current revision before authorized changes. Perform the requested interaction through supported operations and inspect the resulting state. Record any behavior that still requires a real desktop or device.
