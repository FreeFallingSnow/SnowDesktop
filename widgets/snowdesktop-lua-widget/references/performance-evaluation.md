# Component performance evaluation

```powershell
& $SnowWidget docs command/profile command/preview
(& $SnowWidget capabilities | ConvertFrom-Json).performanceProfile
```

## Choose the measurement

State the question first. An idle widget, a continuous redraw and a user interaction exercise different work. Use the advertised workload, modules and sampling options that address the question. For live services, GPU presentation or real input, also observe the running desktop.

Check the package first. Capture into a fresh directory outside the package. Record tool and host versions, package contents, storage, data state, surface, span, DPI, display and power conditions, warmup and sampling choices. Keep private inputs out of shared artifacts.

## Interpret and compare

Verify the command succeeded and the requested report and samples exist. A PNG or an empty trace alone cannot support a cost claim. Check missing intervals and what the selected counters actually include.

Separate elapsed time, CPU and process-wide resource use. Nested scopes may overlap and include native work. Avoid adding overlapping costs, dividing shared cache totals between instances or attributing process GPU use to one widget. A redraw count cannot establish presented frame rate.

For comparisons change one factor, alternate run order, repeat matched runs and retain raw values and their spread. Identify the dominant observed work. Report noise, measurement overhead, missing evidence and how closely the measured workload matches the requested scenario.
