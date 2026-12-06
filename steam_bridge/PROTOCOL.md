# SnowDesktop Steam Bridge protocol v1

The bridge normally runs one-shot commands. The opt-in `presence` command
attempts one Steam API session per process. Its `--parent-handle` and
`--stop-handle` arguments are inherited Windows handles. It exits with code 0
when the host exits or signals the stop event, code 4 if Steam initialization
fails, and code 5 if the session loses its Steam connection. While enabled, the
host waits 30 seconds after the child exits before starting a fresh bridge
process. The bridge leaves Steam client startup to the user. The host enables
this session only when the saved General setting requests Steam running status
(default: off) and a compatible SDK-enabled bridge is available. Background
component, icon-pack, and theme synchronization reads only local Steam caches.
The bridge does not host an always-on server, accept arbitrary executable paths, change subscriptions without an
explicit command, or load component code.

`configuration` is the only command that never initializes Steam. It reports
the compiled version, expected App ID (`5080330`), Windows depot ID (`5080331`),
protocol version, and whether the binary was built with Steamworks. Packaging
and local-development scripts use it to reject stale or placeholder binaries.
The resident host also requires an exact application-version and protocol
match before it exposes Steam-backed features or Workshop entry points.

`entitlement status` initializes Steam for App ID `5080330`, requires an
online signed-in user, and returns `owned` from `ISteamApps::BIsSubscribed()`
for that current account and App ID. It does not treat installation as proof of
ownership and does not relaunch the process through Steam.

The SnowDesktop host invokes this command after every application startup when
the Bridge and Steamworks runtime are present, including when SnowDesktop.exe
was started directly. A successful ownership result is stored for 30 days in a
current-Windows-user DPAPI-protected cache. Temporary Steam or Bridge failures
do not renew or revoke an unexpired cache. An authoritative `owned: false`
result revokes the cache immediately.

## Transport

- Arguments use the native Windows Unicode command line.
- Successful output is UTF-8 JSON on stdout.
- Errors are UTF-8 JSON on stderr and use a nonzero process exit code.
- Long-running commands emit newline-delimited progress objects on stdout,
  followed by one final object containing `"ok": true`.
- All Steam identifiers are JSON strings so JavaScript consumers do not lose
  64-bit integer precision.
- `status` reports both expected and runtime App IDs. Every runtime command
  rejects a Steam context whose actual App ID differs before accessing
  Workshop content.
- `entitlement status` returns `loggedOn`, `owned`, and the current `steamId`.
  `owned: false` is an authoritative successful query, while initialization or
  sign-in failures are errors and must not be interpreted as ownership.

Exit codes:

| Code | Meaning |
|---:|---|
| 0 | Success |
| 3 | Bridge was built without Steamworks |
| 4 | Steam initialization or interface failure |
| 5 | Steam operation or requested item failure |
| 6 | Download or upload timeout |
| 64 | Invalid command line |

### Shared widget rooms v2

SDK-enabled `configuration` advertises `widgetMultiplayerProtocolVersion: 2`
and `multiplayer.lobby.v2`. The host also requires the matching Bridge version
and Steam App ID. The private `widget-multiplayer` worker uses two explicitly
inherited pipe handles with fixed-size v2 frames and an owned child lifetime.
The normal JSON CLI protocol remains version 1.

The worker uses an online, entitled Steam user and keeps at most one private
two-player lobby per host. With the room card shown and Steam running status
enabled, the host listens in the background and automatically joins valid
invitations from Steam friends for the current app. With running status off,
the worker starts when the user creates a room or selects Join in Steam. The
host accepts the room ID from that explicit Steam request. The worker checks
the room protocol marker before and after joining. Only the other current
member can send messages. The application routes messages by package UUID,
version and source to an authorized Lua instance. The host keeps Steam IDs
and friend details within its native settings and Bridge boundary. Payloads
are UTF-8 with a 1024-byte limit and per-direction room quotas.
When a room ends with Steam running status off, the host closes the worker.
The host reserves the `snowdesktop.room.participation` channel for readiness
announcements. A `+` or `-` prefix followed by the package channel announces
or withdraws the sender's participation. A host still waiting for readiness
can send `?` with the same package channel. A participating peer answers with
`+`, even if it has already seen the requester's readiness. These messages
are handled by the host and never delivered to Lua. The Bridge uses the same
v2 lobby envelope.

## Content contract

One Workshop `PublishedFileId` represents one SnowDesktop package. Its content
folder contains exactly one authoritative artifact named `package.snowwidget`.
The default developer metadata is:

```json
{"format":"snowdesktop-widget","artifact":"package.snowwidget","protocolVersion":1}
```

Metadata, Workshop ownership, and Steam's install folder are untrusted inputs.
The SnowDesktop process must:

1. verify the returned consumer App ID and reject banned/incompatible items;
2. canonicalize the Steam install path without following reparse points;
3. require exactly one regular `package.snowwidget` artifact;
4. copy it into the normal component staging directory;
5. run the full archive and manifest validator;
6. bind `(providerId, PublishedFileId, ownerSteamId)` to the package UUID;
7. require confirmation for source, permission, or network-domain expansion.

The resident host obtains subscription state from Steam's local
`appworkshop_<AppId>.acf` cache instead of periodically launching this Bridge.
It treats that state as authoritative only after a complete parse with the
expected App ID. A newly subscribed package is copied, validated, and installed
automatically; a changed package is updated automatically unless permissions or
network domains expand. The host persists the last authoritative subscription
set separately for each Steam `ActiveUser`. An item missing from the same known
account's next complete snapshot is an unsubscription, unless another remembered
account still subscribes to it. A newly observed account only establishes its
baseline and cannot remove packages installed by another account. Unsubscription
unloads live instances but must not delete their layout records or per-instance
storage, so subscribing again can restore them. Missing, partially written, or
in-progress cache states must never trigger removal. Bridge commands remain the
authoritative boundary for explicit Steam operations and creator verification.

## Progress objects

Downloads emit:

```json
{"event":"download-progress","publishedFileId":"123","available":true,"downloaded":4096,"total":8192,"state":16}
```

Uploads emit:

```json
{"event":"publish-progress","publishedFileId":"123","status":3,"processed":4096,"total":8192}
```

Callers must ignore unknown fields and event names for forward compatibility.
`protocolVersion` changes only when an incompatible transport or content
contract is introduced.

## Component publishing workflow

The higher-level creator commands share the Workshop Manager project store and
package pipeline:

```text
workshop component-plan --source DIR --data-directory DIR [policy options]
workshop component-publish --source DIR --data-directory DIR [same options]
    --plan-sha256 HASH (--confirm-create|--confirm-update)
```

`--data-directory` is mandatory so an Agent cannot silently create a second
project store. Both commands use its `SteamWorkshopManager` child for project
associations and staging. `component-plan` performs local inspection,
validation, and packaging, but never initializes Steam or submits an item. Its
single JSON result includes the action, target item, content hash, localizations,
preview, tags, visibility, change note, required confirmation and `planSha256`.
Check `configuration.componentPlanApprovalProtocolVersion = 1` before using
the approval-bound workflow.

`component-publish` requires the digest of the reviewed plan and the matching
confirmation flag. It rebuilds the plan from the same inputs. A digest mismatch
returns `stale_plan` before saving the project or connecting to Steam. Obtain
approval for a fresh plan after such a mismatch. The digest covers the project
and data directory, package, operation, target item, listing values, image
hashes and other submission options. Temporary artifact paths and provisional
new-project IDs do not affect it. New items require `--confirm-create` and
default to public, with `--visibility private|friends|public|unlisted` available
as an override. Bound items require `--confirm-update`. The command emits
`component-plan` and `component-publish-progress` JSON Lines before the final
result. A newly allocated PublishedFileId is persisted as soon as Steam returns
it, including when upload or a later localization fails.

Source policies are persistent per local project. Package text submits all
supported manifest localizations; Steam text preserves the listing during an
update; manual English requires an explicit title. Local preview/tags submit
the corresponding project values, while Steam preview/tags preserve the
remote values. Steam-managed sources are invalid for creation. When the packed
SHA-256 is unchanged, listing, preview, tag, and visibility changes use a
metadata-only update unless `--force-content` is specified.

For a standalone tag update on an existing item, Workshop Manager provides
**Read Steam tags** and **Publish tags**. Its tag-only action requires no
component archive.

### Component preview gallery

`configuration.componentPreviewGalleryProtocolVersion = 1` advertises this
additive publishing contract. Component schema/API versions remain 2; this
metadata adds no runtime dependency. Use matching bundled `snowwidget` and
bridge versions when publishing a gallery.

The manifest keeps `preview` as the primary cover and may add `previewGallery`,
an ordered array of up to seven package-relative PNG/JPG/GIF paths. Each
additional image must be nonempty and strictly smaller than 1 MiB. Paths must
be safe, distinct under Windows path comparison, and present in the package.
The primary cover is separate from the array. All images form one public
Steam gallery; there are no per-language image variants.

With local preview policy, `component-plan.preview.gallery` is an ordered
array of source image paths and prepared SHA-256 hashes. Source paths remain
usable after the offline CLI exits; frozen copies live only for that attempt.
`null` preserves additional
previews (including legacy manifests); `[]` removes only this tool's images.
Steam preview policy preserves both primary cover and gallery. The Manager
confirmation displays the frozen cover and gallery. Prepared files and staged
upload copies are checked against their hashes before submission. Gallery
images are submitted once, on the base update, independently of listing text
localizations.

Managed filenames reserve
`SnowDesktop-widget-<package UUID>-<0..6>-<64 lowercase SHA-256 digits>.<extension>`.
After verifying item ownership and package identity, updates remove only
matching image names for this package, in descending Steam preview index
order, then append the new images. Manually uploaded images, videos and other
packages' images are preserved. Do not manually use this reserved namespace.

## Author query and association

`workshop list-published --page N` returns the current Steam user's published
items, 50 items per page. Each result includes owner and App IDs, metadata,
primary preview URL, tags, timestamps, visibility and ban state, plus
subscriptions, favorites, website views, and comments. Steam IDs and
PublishedFileIds remain JSON strings.

The Manager writes additive association fields into developer metadata:

```json
{"format":"snowdesktop-widget","artifact":"package.snowwidget","protocolVersion":1,"packageId":"UUID","version":"1.2.3"}
```

Association is accepted only when the current user owns the item, its Consumer
App ID matches, and `packageId` matches the validated local manifest UUID.


## Theme workflow protocol 1

`configuration` adds `themeWorkflowProtocolVersion: 1` and capabilities
`workshop.widget.v1` / `workshop.theme.v1`. Hosts require the theme capability,
compatible bridge protocol/application version, matching App ID and compiled
Steamworks support; the executable's existence is insufficient. Existing widget
commands and bridge transport protocol 1 remain compatible. Theme package version
1 and taskbar private protocol 13 have separate version boundaries.

```
workshop theme-plan --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY
workshop theme-publish --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY --package-sha256 HASH --cover-sha256 HASH --confirm-create
workshop theme-publish --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY --package-sha256 HASH --cover-sha256 HASH --confirm-update
```

`theme-plan` is offline, including SDK-free builds. The directory contains
`package.snowtheme`, `cover.png` and `theme.json` (private preparation manifest
`snowdesktop.theme-preparation`, version 1, rootId, title, packageSha256,
coverSha256, preparedAt Unix seconds). Cover must be PNG, 1024 x 1024 and strictly
below 1 MiB. Plan output binds both hashes and an existing authored item ID.
Publication requires matching hashes and exactly one appropriate confirmation.
Preparation expires after 15 minutes. Symlinks/reparse points are refused.

All online calls are bridge-owned. Before updates the logged-on author and
Consumer App ID are checked. Agreement-required states return an error without
acceptance. A local exclusive association lock prevents concurrent clicks. The
association under `ThemeWorkshop/SHA256(rootId).json` is atomically journaled
immediately after creation and before upload, so failed uploads reuse the item.
An ambiguous creation without a returned ID blocks automatic retry to avoid
creating duplicates. Progress and terminal JSON report PublishedFileId as a
string; errors are nonzero exits. Host cancellation terminates its one-shot
bridge child; the journal remains durable.

Uploaded content contains exactly `package.snowtheme`; cover is staged separately
and neither preparation nor journal is uploaded. Theme metadata is:

```json
{"format":"snowdesktop-theme","artifact":"package.snowtheme","themeWorkflowProtocolVersion":1,"themeId":"theme/id","packageSha256":"SHA256"}
```

Global themes and their custom quick-panel/popup dependencies share one item.
`list-subscribed --details` adds an authoritative flag and current steamId after
complete enumeration. Changed enumeration/query failure is an error; partially
cached/downloaded items retain their state flags. Themes use the existing
subscribe/unsubscribe/download commands. The host validates and transactionally
installs completed whole packages without applying them. Old widget callers
continue to consume the existing additive response fields.

The optional `list-subscribed --include-locally-disabled` flag enumerates the
active account's full subscription membership. In this mode each item reports
`subscribed: true` and a boolean `disabledLocally`. The raw `state` bitmask
retains Steamworks semantics. The host restores a pending local Workshop widget
only when the same online account has an enabled subscription.

This protocol does not authorize an unattended online publication, agreement
acceptance or credential handling. Offline tests replace only Steam boundary
calls; live ownership, creation, download and Settings UI behavior require a
separate authorized runtime acceptance.

## Icon pack workflow v1

Configuration advertises `iconPackWorkflowProtocolVersion: 1` and capability
`workshop.icon-pack.v1`. Widget and theme workflow versions remain unchanged.

```text
workshop icon-pack-plan --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY
workshop icon-pack-publish --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY --package-sha256 HASH --cover-sha256 HASH --preparation-sha256 HASH --confirm-create
workshop icon-pack-publish --prepared ABSOLUTE_DIRECTORY --data-directory ABSOLUTE_DIRECTORY --package-sha256 HASH --cover-sha256 HASH --preparation-sha256 HASH --confirm-update
```

The host creates `package.snowicons`, a 1024 square PNG `cover.png` strictly below
1 MiB, and `icon-pack-preparation.json`. The private preparation records format
`snowdesktop.icon-pack-preparation`, version 1, packageId, title, description,
snapshotHash, packageSha256, coverSha256 and preparedAt (Unix seconds). Preparation
expires after 30 minutes. The bridge validates file boundaries and frozen hashes;
image decoding, rendering and package installation remain host responsibilities.
The host rechecks current group contents and sharing information before launch.
The preparation hash freezes the entire sharing descriptor across process launch.

Uploaded content contains only `package.snowicons`; the cover is staged separately.
The exact canonical upload tag is `Icon Pack`. Metadata is:

```json
{"format":"snowdesktop-icon-pack","artifact":"package.snowicons","iconPackWorkflowProtocolVersion":1,"packageId":"group-32-lowercase-hex","packageSha256":"SHA256"}
```

Authored bindings live in `IconPackWorkshop/publications/<packageId>.json`.
An exclusive per-package lock, explicit create/update confirmation, account and
remote owner checks, and durable pre-create/created-ID journals protect retries.
An exclusive file lease under `IconPackWorkshop/locks` also prevents concurrent
publishers in different Windows sessions; this scratch directory is not backed up.
An uncertain creation with no returned ID blocks another create. Cancellation
terminates the one-shot bridge child; retained IDs are reused for upload retries.
`icon-pack-progress` events carry the publication stage. The terminal result
includes the independent workflow version and a string publishedFileId.

The host reads the existing authoritative `list-subscribed --details` response.
Only complete, installed, metadata/hash-matching packages replace managed groups.
Display titles never identify a group: each Workshop item has an isolated local
group identity, per-account ownership, and per-group image names. Shared image
bytes retain independent local/group/subscription ownership. Synchronization does
not rewrite applied Dock or large-icon references. Full backups retain the v3
library index and publication journals; covers and temporary preparations rebuild.
Settings IPC is version 46 and carries metadata and image paths only.

Steamworks category-title CSV import currently ignores the exported title keys;
the configured canonical `Icon Pack` tag and its ten translations remain usable.
No workflow command accepts the Steam agreement or publishes without confirmation.
