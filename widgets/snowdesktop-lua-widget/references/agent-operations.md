# Settings and assistant actions

```powershell
& $SnowWidget docs feature/agent.settingDescriptions type/SnowSettingField
& $SnowWidget docs feature/agent.actions type/SnowAgentAction type/SnowAgentArgument
```

## Explain a setting

Trace the field through validation, persistence and the final consumer. Write its English assistant description beside the declaration. State what changes, the affected instance or placement, units, prerequisites, precedence and side effects. Describe what the user sees when a setting is disabled or overridden. Keep localized display text separate.

## Expose an action

Inspect the descriptor and event types named by the target. Choose a stable operation ID and typed inputs. Describe the effect, valid input, defaults and observable result in English. Validate the current target and preconditions when handling the event. Respect access controls and user-gesture requirements. Keep privileged actions behind their normal consent path.

## Verify through the host

Use the target's application control catalog to inspect the loaded instance. Compare the exposed descriptions and input schema with the implementation. For an authorized action, verify delivery and then read back the actual result. Check an omitted optional input, invalid input and denied access when relevant. A delivery acknowledgement alone cannot establish that a write succeeded.
