# Design a widget with the user

Use this for a new widget or an open design problem. Keep a focused repair focused. Use the [target's entry points](../api-v2.md#choose-a-form-and-an-entry-point) to establish which proposals can actually work.

## Establish what this agent can show

Check available capabilities independently. Having a renderer does not mean the agent can view its output. Image generation, image inspection, browsing and control of a live instance are separate.

| Available evidence | Useful next step |
| --- | --- |
| User references or an existing version | Inspect them where possible. Identify what to preserve and what can change. If an image is inaccessible, ask which visible traits matter most. |
| Access to comparable products | Research the closest interaction or layout question. Use primary documentation, actual screenshots or source. Explain what transfers and where host constraints differ. |
| Concept generation or sketch tools | Offer a visual direction when appearance is still open. Label it as a concept. A simple annotated sketch can settle placement and hierarchy. |
| Text only | Describe the resting state, the first action and the result in the user's terms. Explain the visible difference between alternatives. |
| Target rendering or live control | Use the strongest available evidence to [check the implementation](../validation-and-packaging.md#finish-development). Record any gap in visual or interaction verification. |

Use only capabilities available and allowed for this task. If external research is unavailable, reason from the provided material and accessible local examples. Identify assumptions. Keep user content and private screenshots out of external searches.

## Form a recommendation before asking

1. Determine what the user wants to see or accomplish without leaving their current activity. Identify the primary reading, the frequent action and what can wait until expansion. For decorative or animated work identify the intended impression and response to input.
2. Inspect relevant examples. Compare how they solve the same problem, including how users discover the action, where details live and what happens in little space. Cite external sources you actually used. Adapt the principle to this host. Respect asset rights.
3. Check the proposed placement, add path, data access and interactions against the selected build. Keep unavailable features out of the recommendation. Anticipate first run, an empty or unavailable state, and return from a secondary surface.
4. Recommend a direction and explain its consequence. Offer an alternative when it would change how the person uses the widget. Avoid asking the user to invent a design from scratch.

## Agree on the direction

When the brief leaves the design open, ask before committing to it. Use the user's language and the best medium available. A useful question connects a concrete choice to a benefit. For example, “Should the main view favor a reading you can see from across the room, or several readings you can compare at your desk?” Recommend one based on the intended use.

Ask only about unresolved decisions that affect the result. Cover the intended home and main action first if unknown. Ask about reference, mood or density when they would change the visual direction. Offer a concept if useful and possible. Wait for the requested choice, continue independent research during the wait and honor explicit delegation. If the user asked to see a concept first, get their reaction before implementing.

## Carry the decision into implementation

Record a short working description in the conversation. Include what appears at rest, what changes on interaction, what must remain recognizable at other sizes and any deliberate departures from a reference. Preserve the user's decisions through revisions. No separate design document is required.

Open `layout-patterns.md` in this folder for the relevant visual decisions. Use the [layout workflow](../layout-system.md) for implementation. Return to the agreed description and the same reference during review. If a host limitation forces a meaningful change, show the consequence and resolve it with the user.
