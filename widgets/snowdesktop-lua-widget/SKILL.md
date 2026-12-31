---
name: snowdesktop-lua-widget
description: Design, create, edit and verify SnowDesktop Lua widgets. Use for widget placement and Add Widget choices, API discovery, layout, catalog samples, troubleshooting, profiling, packaging, Workshop images, publication and updates.
---

# SnowDesktop Lua Widget

Edit the authorized component development directory or an explicitly requested source checkout. Inspect installed packages read-only. Preserve the UUID of an existing widget. Keep evidence and temporary files outside the package.

## Use the bundled tools

Set `$SkillRoot` to the directory containing this file. In a checkout or when targeting a specific trusted build, set `$TargetExe` to its SnowDesktop.exe. For the bound installation set `$TargetExe = $null`. No installation step is needed.

```powershell
$resolve = Join-Path $SkillRoot 'scripts/resolve_tools.ps1'
$tools = & $resolve -HostExecutable $TargetExe
$SnowWidget = $tools.SnowWidget
$HostExe = $tools.HostExe
$tools
```

Keep documentation, checks, preview, packaging and publication on this build. Use the target's built-in documentation for facts, including when the editor has a local declaration library. Re-resolve after switching builds.

## Look up only what you need

When `$tools.HasDocs` is true, choose the shortest route. Read the detail of each API you intend to use. Reuse results within this build. If the index lists `guide`, use its short directory for decisions that span APIs. Follow only relevant IDs under `Related`. On earlier builds browse manifest, feature and type entries instead.

| Starting point | Query |
| --- | --- |
| Unknown capabilities | `& $SnowWidget docs` for kinds, counts and namespaces |
| Unfamiliar widget options | `& $SnowWidget docs --list guide`, then request the relevant `guide/name` entries together |
| Known category | `& $SnowWidget docs --list $Kind` or append a name prefix |
| Known intent | `& $SnowWidget docs --search @Words` with a few English terms |
| Known names | `& $SnowWidget docs @Ids` with one or more exact `kind/name` strings |

For example, `& $SnowWidget docs command/preview manifest/defaultSize` reads both entries in one call. Follow referenced types only as needed. Request `docs --all` only for a full export. If a query misses, drop a term and browse the kind. Check a coverage warning with `docs --check`.

On older tools use `& $SnowWidget --help` for supported commands and select only relevant fields from `capabilities` or the matching structured contract. A miss, a missing field and an empty result each need [investigation](references/api-troubleshooting.md) before concluding that an API is unavailable. Never substitute a different installation.

## Before choosing a design

For new widgets and substantial redesigns, start with [what to build and where to add it](references/api-v2.md#choose-a-form-and-an-entry-point). For a focused fix keep the existing design and reproduce the issue first.

Check what the current agent can research, generate, render, inspect and operate. When `$tools.DesignGuides` is set, open `layout-design.md` there for research and a recommendation. Use `layout-patterns.md` there for composition, interaction and visual review. Basic includes the full implementation and publishing workflow.

Use explicit requirements and supplied references. When the direction is open, ask the user about the intended use and the important visual or interaction choice before implementing. Recommend an option and explain the tradeoff using evidence you can provide. Respect an explicit request to choose autonomously. Do not ask the user to select API names or repeat settled decisions.

## Follow the requested workflow

Start with the matching guide. Each lookup below a guide's heading is a read-only example for the target. Skip queries already answered. Set `$Widget` to the package directory.

| Work | Read |
| --- | --- |
| Choose where and how users add it, create or change a package, select APIs, handle data or permissions | [Implementation](references/api-v2.md) |
| Implement sizing and interactions on each surface | [Layout and sizing](references/layout-system.md) |
| Populate catalog previews and check initial state | [Preview data and first use](references/api-v2.md#populate-the-catalog-preview) |
| Render and inspect actual output | [Visual verification](references/visual-authoring.md) |
| Prepare a Workshop cover or gallery | [Public images](references/workshop-publishing.md#prepare-the-cover-and-gallery) |
| Expose settings and actions to assistants | [Agent operations](references/agent-operations.md) |
| Explain a discrepancy or missing value | [API troubleshooting](references/api-troubleshooting.md) |
| Measure cost or compare changes | [Performance evaluation](references/performance-evaluation.md) |
| Check a change or deliver an archive | [Validation and packaging](references/validation-and-packaging.md) |
| Create or update a Workshop item, listing or tags | [Workshop publishing](references/workshop-publishing.md) |

Finish new builds and updates with [delivery checks](references/validation-and-packaging.md#finish-development). Include the relevant first publication or update option when supported. Obtain approval for the exact Workshop change before submission.
