---
name: snowdesktop-lua-widget
description: Create, edit, debug and validate SnowDesktop Lua widgets with widget.json and main.lua. Use for API discovery, previews, performance checks, packaging and Steam Workshop publishing or updates.
---

# SnowDesktop Lua Widget

Work in the authorized development directory opened from SnowDesktop's
**Settings → Widgets → Component Development Tools**. For explicit maintenance
of built-in packages or the Skill, work in the authorized checkout. Inspect
installed packages read-only. Preserve the UUID of an existing widget.

## Use the bundled tools

Resolve `$SkillRoot` to the directory of the loaded SKILL.md. For an installed
Skill use the bound installation. For a checkout or a different trusted build,
pass its explicit `-HostExecutable` to the resolver. No Skill installation is
needed. Keep lookup, lint, preview and packaging on that same build.

```powershell
$resolve = Join-Path $SkillRoot 'scripts\resolve_tools.ps1'
$tools = & $resolve  # For a checkout use: $tools = & $resolve -HostExecutable $TargetExe
$SnowWidget = $tools.SnowWidget
$HostExe = $tools.HostExe
$tools
```

When `HasDocs` is true, use the smallest useful lookup. Skip discovery for a
known ID. Each row below is an alternative.

| Need | PowerShell |
| --- | --- |
| Discover kinds and namespaces | `& $SnowWidget docs` |
| Browse summaries without knowing names | `& $SnowWidget docs --list topic` or `& $SnowWidget docs --list function draw.` |
| Find candidates by English keywords | `& $SnowWidget docs --search disk history` |
| Get usage, parameters and constraints together | `& $SnowWidget docs draw.text node/button` |
| Inspect a referenced type or property | `& $SnowWidget docs type/SnowRect property/textAlign` |

Before coding, read the selected entries by exact name. Follow type links
only for fields still unclear. If a search misses, drop a keyword or browse
the relevant kind and prefix. On a coverage warning run `docs --check`.
Reserve `docs --all` for a complete export. Check support separately from permission and live
data availability. An empty search, omitted field or empty preview cannot
establish that a feature is unsupported.

For older builds or structured processing, filter `capabilities` for features,
`api-contract` for callable functions, `system-contract` for topics and tasks,
and `view-contract` for nodes, properties and events. When a fact is absent,
check the matching implementation or probe the target, then report any
remaining uncertainty. Never silently switch to a copied tool or another build.

## Author and verify

- For a new package use `scripts/init_widget.ps1` with a new `-Destination`,
  `-Slug`, `-Name`, `-Author` and the selected `-HostExecutable $HostExe`.
  Check the target's supported versions and `& $SnowWidget locales --host $HostExe`.
  Translate literal keys for the declared locales.
- Keep resources inside the package. Load resources and modules during setup.
  Keep I/O, subscriptions and persistence out of rendering. Use the surface
  bounds and palette for each callback. Let the host compose the outer material.
- Declare only the features and permissions in use. Probe optional dependencies.
  Publish a supporting host before requiring new features in Workshop packages.
- Set `$Widget` to the package directory and run `& $SnowWidget lint $Widget`. For changed visuals
  use `preview` and inspect the result. Verify interactive behavior in the host.
  Use `& $SnowWidget --help` for current command options.

## Read only the relevant workflow

| Goal | Guide |
| --- | --- |
| Implement and verify layout, sizing or visuals | [Layout and sizing](references/layout-system.md), [visual review](references/visual-authoring.md) |
| Explain settings and actions to assistants | [Agent operations](references/agent-operations.md) |
| Look up a lifecycle example | Search the [scenario notes](references/api-v2.md) for the relevant section. |
| Diagnose a discrepancy or a missing result | [API troubleshooting](references/api-troubleshooting.md) |
| Validate, preview or export a package | [Validation and packaging](references/validation-and-packaging.md) |
| Measure performance | [Performance evaluation](references/performance-evaluation.md) |
| Create or update a Workshop item, listing or tags | [Workshop publishing](references/workshop-publishing.md). Review the exact changes with the user and obtain approval before submitting. |

When `$tools.DesignGuides` is set, that directory also offers optional
`layout-design.md` for design decisions and `layout-patterns.md` for worked
Lua examples. Open only the relevant guide when a design question arises.

Treat examples as illustrations. Use the target tool for support and constraints.
For authorized native helpers, check the host's permission, consent and package
validation requirements before use.
