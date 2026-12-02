# Task guidance

1. **Understand the requested result.** The user may want an explanation, the current setting, a configuration change, an app surface opened, or a screenshot, recording or demo. Inspect the state that bears on the request. When the user names another product or operating system, identify the effect they want to reproduce.
2. **Resolve open decisions one at a time.** Assume the user is new to SnowDesktop. Explain what you found in everyday terms. For an open-ended first-time or whole-desktop setup, start from the priorities the user has already shared. Ask about everyday use when it is unclear. Wait for each answer and use later turns for remaining choices that materially change what is visible, how it is reached, or how much space it takes. Continue when the user has answered or delegated those choices. Explain options through what the user would see or do. Make routine, reversible details part of the proposal.
3. **Work within the request.** Use the current state or product documentation to answer questions. For requested changes, discover the controls supported by the running version and explain consequential effects before applying them. When organizing desktop items, [choose components](#choose-components-for-desktop-organization) before deciding their size and position. Use the [desktop layout guidance](tasks/desktop-layout.md) for placement and visibility.
4. **Verify the requested result.** For configuration, read back the changed settings and inspect the intended composition. Verify opening, searching, or other feature behavior when the user asks to use or troubleshoot it. For screenshots, recordings and demos, confirm that the requested files were produced. For informational requests, answer with the relevant findings.

## Choose components for desktop organization

On a mixed desktop, identify application launchers, loose files and folders, and existing folders the user wants to browse. Choose the component for each kind of content before planning how to display it.

| Content or goal | Component |
| --- | --- |
| Application launchers and app shortcuts organized by purpose | **Collection** (`collection`) |
| Several Collections accessed through tabs in one place | **Collection Group** (`collection-group`) |
| Loose files and folders already on the desktop | **Desktop Files** (`file-categories`). Create or reuse a component for each useful purpose, such as Project Materials or To Process. |
| Browse an existing folder from the desktop | **Folder Mapping** (`folder-mapping`). Show the folder's contents in place. |
| Several Desktop Files or Folder Mapping components accessed through tabs in one place | **File Group** (`file-group`). Each tab is a source component. |

For example, keep desktop contracts and reimbursement receipts in two Desktop Files components, then combine them in a File Group if the user wants one entry. Documents and images are file-type filters within each source. Use a Collection for the apps used to work with those files.

Use the [membership controls](references/desktop-editing.md#batch-layout) for the chosen component. Read back file ownership and group children after applying the changes. If the running host cannot place the selected files through a supported operation, keep them in place and report which placements still need to be made.
