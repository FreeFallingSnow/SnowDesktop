---
name: snowdesktop-lua-widget
description: Create, edit, debug and validate SnowDesktop Lua widgets with widget.json and main.lua. Use for API discovery, layout implementation, previews, profiling, packaging and Steam Workshop releases or updates.
---

# SnowDesktop Lua Widget

Edit the authorized component development directory or an explicitly requested source checkout. Inspect installed packages read-only. Preserve the UUID of an existing widget. Keep evidence and temporary files outside the package.

## Use the bundled tools

Set `$SkillRoot` to the directory containing this file. Resolve the bound installation once. In a checkout or when targeting a different trusted build, set `$TargetExe` to its SnowDesktop.exe and pass `-HostExecutable $TargetExe` to the resolver. No installation step is needed.

```powershell
$resolve = Join-Path $SkillRoot 'scripts/resolve_tools.ps1'
$tools = & $resolve
$SnowWidget = $tools.SnowWidget
$HostExe = $tools.HostExe
$tools
```

Keep documentation, checks, preview, packaging and publication on this build. Use the target's built-in documentation for facts, including when the editor has a local declaration library. Re-resolve after switching builds.

## Look up only what you need

When `$tools.HasDocs` is true, choose the shortest route. Read the detail of each API you intend to use. Reuse results within this build.

| Starting point | Query |
| --- | --- |
| Unknown capabilities | `& $SnowWidget docs` for kinds, counts and namespaces |
| Known category | `& $SnowWidget docs --list $Kind` or append a name prefix |
| Known intent | `& $SnowWidget docs --search @Words` with a few English terms |
| Known names | `& $SnowWidget docs @Ids` with one or more exact `kind/name` strings |

For example, `& $SnowWidget docs command/preview manifest/defaultSize` reads both entries in one call. Follow referenced types only as needed. Request `docs --all` only for a full export. If a query misses, drop a term and browse the kind. Check a coverage warning with `docs --check`.

On older tools use `& $SnowWidget --help` for supported commands and select only relevant fields from `capabilities` or the matching structured contract. A miss, a missing field and an empty result each need [investigation](references/api-troubleshooting.md) before concluding that an API is unavailable. Never substitute a different installation.

## Follow the requested workflow

Start with the matching guide. Each lookup below a guide's heading is a read-only example for the target. Skip queries already answered. Set `$Widget` to the package directory.

| Work | Read |
| --- | --- |
| Create or change a package, select APIs, handle data or permissions | [Implementation](references/api-v2.md) |
| Implement sizing and interactions on each surface | [Layout and sizing](references/layout-system.md) |
| Prepare assets, render and review previews | [Visual verification](references/visual-authoring.md) |
| Expose settings and actions to assistants | [Agent operations](references/agent-operations.md) |
| Explain a discrepancy or missing value | [API troubleshooting](references/api-troubleshooting.md) |
| Measure cost or compare changes | [Performance evaluation](references/performance-evaluation.md) |
| Check a change or deliver an archive | [Validation and packaging](references/validation-and-packaging.md) |
| Create or update a Workshop item, listing or tags | [Workshop publishing](references/workshop-publishing.md) |

Verify the requested outcome and report what was observed, including any untested live behavior. Obtain approval for the exact Workshop change before submission.

When `$tools.DesignGuides` is set and design advice is useful, open `layout-design.md` there for composition and visual decisions or `layout-patterns.md` for worked examples. Both editions share the complete development and release workflow.
