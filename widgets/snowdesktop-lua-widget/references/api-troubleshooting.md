# Investigate missing capabilities or data

## Identify where evidence ends

1. Record the resolved executable paths, tool version, authoring revision, package identity, surface and the original symptom. Reproduce with the smallest relevant input.
2. Search the target by a broader term. Try a related noun or browse a kind and prefix. A data source may be exposed through another operation. Inspect the exact entry and related types, including availability, conditions, permissions and side effects.
3. Compare documentation coverage with the target's exported contract. Inspect only the relevant collection. If a command is missing from the index, check the target's help directly.

```powershell
& $SnowWidget docs --check
& $SnowWidget docs command/api-contract command/system-contract command/view-contract
```

## Separate support from availability

Check the running instance, requested scope, granted access, provider availability and sample age. Distinguish an absent field from a valid zero. Compare the same operation and input under a known working condition. Record the raw result before conversion or filtering.

For a chart, inspect the topic's own history declaration and the value type before arranging local sampling. Compare a direct reading with the same device, units and time window. For example, `& $SnowWidget docs --search gpu` discovers both relevant data and diagnostics. Check the live result separately from synthetic preview data.

## Report a discrepancy

When documentation, exported facts and observations disagree, trace the registration, validation and implementation at the matching [SnowDesktop revision](https://github.com/FreeFallingSnow/SnowDesktop). A different build only provides a lead. If evidence is incomplete, state what remains unknown and which observation would resolve it.

For a confirmed defect, prepare a concise [issue report](https://github.com/FreeFallingSnow/SnowDesktop/issues) with versions, source revision if known, the exact lookup, minimal package or snippet, steps, expected and observed outcomes, and sanitized logs. Separate preview and live results. Share the draft with the user and get authorization before posting.
