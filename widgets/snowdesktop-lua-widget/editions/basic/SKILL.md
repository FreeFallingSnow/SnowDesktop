---
name: snowdesktop-lua-widget
description: Create, edit, and validate SnowDesktop Lua widget packages using the installed host contracts and snowwidget CLI. Use for SnowDesktop packages with widget.json and main.lua.
---

# SnowDesktop Lua Widget

Work in the development component directory the user opened from **Settings → Widgets → Component Development Tools → Open Development Components Folder**. Confirm the target is inside the authorized workspace before writing. Inspect installed packages in place and edit the authorized development copy.

## Read the installed contracts

Set `$SkillRoot` to the directory containing this installed file. Use its
`bin\snowwidget.exe` to query the capabilities and contracts relevant to the task.

```powershell
$SnowWidget = Join-Path $SkillRoot 'bin\snowwidget.exe'
& $SnowWidget capabilities
& $SnowWidget api-contract
& $SnowWidget view-contract
& $SnowWidget system-contract
```

Use the LuaLS declarations at `library/snowdesktop-v2.lua` for editor signatures.
Check host support for optional features before using them and declare only
the resources, features, and permissions the package uses.

## Edit the package

- A package has `widget.json` and `main.lua`. For a new widget, run
  `scripts/init_widget.ps1` from the Skill with a new `-Destination`,
  `-Slug`, `-Name`, and `-Author`. Replace the starter content. Preserve the
  UUID when editing an existing widget.
- Use `schemaVersion` and `apiVersion` 2, a SemVer package version, and a
  positive `dataVersion`. Use English manifest fallbacks and translate
  literal `l10n.tr` keys in each declared locale. Keep resource paths inside
  the package with no absolute paths, traversal, or links to external files.
- Return one `widget.define` descriptor with one desktop rendering path,
  either `view` or `render`. Use the supplied surface bounds and host theme
  values. The host composes the outer material, shape, and border.
- Load declared resources and modules at entry scope. Keep I/O, resource
  creation, subscriptions, and storage writes outside render callbacks.
  Use `state` for transient values and `storage` for persistent changes.

## Verify the edit

Run `snowwidget lint <package-directory>`. Check permissions when changing
guarded APIs, run relevant existing Lua tests, and use `preview` for changed
visual surfaces. Verify interactions in the host when the requested behavior
depends on input. For a requested installable archive, run `quality` and
`pack`. Pass the matching `SnowDesktop.exe` with `--host` for preview or
pack when the CLI cannot locate it.
