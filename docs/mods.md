# Writing a mod

A mod is a separate repository with a `mod.json` and its sources. The repository may have any
name (`tinkerglass-mod-<id>` is only a convention); the mod ID comes from `mod.json` alone, and an
install rejects two repositories with the same ID. Announce the repository to a proxy to add it
to that proxy's catalog.
The build compiles it with the Android NDK (bionic, API 28) into a standalone release;
the app and `./tg` compose it with the platform bundle.

## What a mod can contain

Mods are not typed: what a mod does follows from what it contains, and one mod can contain
several of these.

| Part | In `mod.json` | Runs / ends up |
|---|---|---|
| Code inside the stock UI | `build.preload` | a library preloaded into `dji_glasses` (hooks, looks, services) |
| Programs | `build.bins` | `mods/<id>/bin/<name>`, own processes |
| Menu entries | `menu` | entries in the Tinkerglass console's Apps that start a program |
| Settings | `config` | shown on the goggles by the Tinkerglass console; stored in `config/<id>.conf` |
| Home | `home` | a row, card, pills, footer line and logs on the console's Home ([Home](#home)) |
| User data | `data` | upload slots in the app; stored in `data/<id>/` |
| Files | `assets` | installed next to the code |
| Code for another processor | `build.images` | a raw image among the assets (the radio's Cortex-M7; see `mods/analog`) |
| A web panel | `web.panel` | sandboxed browser iframe from its installed release or live-reload checkout |

A mod needs code inside the stock UI or a program (or both). Modules whose id starts with
`core.` are first-party and always installed (display, menu, settings, hub); their run and data
folders drop the prefix (`core.hub` → `run/hub/`), and their menu entries stay in the More menu.

## Version compatibility

Schema 3 manifests declare build and load compatibility:

```json
{
  "schema": 3,
  "id": "my_mod",
  "name": "My Mod",
  "version": "1.0.0",
  "summary": "Example mod",
  "sdk": "^1.0.0",
  "platforms": { "zv902": "1.0.1600" },
  "requires": { "core.menu": "^1.0.0", "other_mod": ">=1.0.0 <2.0.0" },
  "conflicts": { "incompatible_mod": "<2.0.0" },
  "build": { "preload": { "src": ["*.c"] } }
}
```

The compatibility contract is:

- `sdk`: SemVer range of SDK versions needed to **build** the mod. This is separate from the
  actual SDK version recorded in a built module.
- `requires` and `conflicts`: maps from mod IDs to SemVer ranges defining which other mods must,
  or must not, be selected for the mod to **load**.
- `platforms`: map from device platform IDs to firmware SemVer ranges on which the mod can load.

Before installation, the planner checks each selected schema 3 mod's `sdk` range against the
bundle's SDK version. It checks that every required mod is selected with a matching version, and
rejects a selected conflicting mod only when its version matches the conflict range. Requirements
are not selected automatically. The planner also checks `platforms` against the target platform
and known firmware; installation rejects an unknown firmware version. An offline preview warns
when firmware compatibility cannot be checked.

The loader checks the SDK major, minor and patch embedded in each preload module before calling
its initializer: the major must match the loader's, and the module's version must be no newer than
the loader's. For example, a loader built with SDK `1.2.3` accepts `1.1.9` and `1.2.3`, but rejects
`1.2.4` and `2.0.0`. This is independent of the manifest range and the planner checks.

The build currently validates the `sdk` range's syntax but does not check the build SDK against it.
A standalone release archive records the SDK it was built with; the reader accepts it under the
loader's rule: the same major as the app's SDK and no newer. A release built with SDK `1.0.0` installs
from an app with SDK `1.1.0`; one built with `1.2.0` or `2.0.0` does not.

What a version adds, so a mod can require it:

| Version | Adds |
|---|---|
| SDK 1.1.0 | the `usbvideo` library (`use`), `build.images` (code for the radio's processor), `menu` `in_settings`, `config` `secret`, the UI toolkit's dimmed rows (`dim`) |
| core.settings 1.3.0 | the `in_settings` row on a mod's Settings page, `secret` fields |
| core.menu 1.1.0 | `TG_LAUNCHED_BY` (`menu` or `request`) in an app's environment; the console's Apps rows count as a press on the goggles |
| core.display 1.1.0 | a UI-hide lease at full opacity keeps the stock blending, so an app's picture under the UI's empty areas shows |
| core.link 1.1.1 | a launch looks past an app's own worker processes (children running the same program) for the app it started |

A launch through core.link (`Launch` with a ready timeout) waits until the app writes its pid to
`run/<id>/ready` (contract `files.app_ready`) once it serves its clients; an app that is started by
the PC and opens an interface of its own (Screen Cast) writes it. Launch requests
([device/sdk/tg_request.h](../device/sdk/tg_request.h), one file per request under `run/menu/launch-`)
start a mod's app as a tap does; [architecture.md](architecture.md#starting-apps-launch-requests)
describes the protocol.

The build, bundle reader and mods page validate manifests against
[`mod.schema.json`](../contract/mod.schema.json). The standalone release reader validates
`release.json` against [`release.schema.json`](../contract/release.schema.json), including its
manifest. Schema validation applies to legacy schema 2 as well as schema 3; malformed fields
accepted by older readers may now be rejected. Unknown properties remain allowed. Runtime checks
also enforce SemVer ranges and relationships that the schemas cannot express, and the release
reader checks archive contents and integrity.

Prerelease versions require a range that explicitly includes them. Schema 2 remains supported for
existing bundles, with unversioned `requires` and `conflicts` arrays; its requirements are added
automatically.

A schema 3 mod is published as a release archive, `tinkerglass-mod.zip`: one archive carrying
the release metadata (`release.json`, described by [release.schema.json](../contract/release.schema.json))
and every file. The release metadata requires `"schema": 1`, independently of the embedded
manifest's schema version. A mod with `web.panel` also carries its
prebuilt panel, with `index.html` as entry point. The release tag is the mod's version,
optionally prefixed with `v`.

For a schema 3 mod in a separate checkout, build a release archive with:

```sh
./tg dev pack --dir=../tinkerglass-mod-my_mod
```

The artifact is `out/tinkerglass-mod.zip`, one archive carrying the release metadata
(`release.json`) and every file. A mod with `web.panel` must also supply
`--panel=<directory>` containing its prebuilt panel, with `index.html` as entry point.
Publish it as the release's only mod asset and use the mod's version, optionally prefixed with
`v`, as the release tag. Add the `tinkerglass-mod` topic in the GitHub repository's About settings;
the proxy and direct CLI downloads reject repositories without it before fetching releases.
The topic is not publisher verification. Hashes detect corruption; they do not prove
who published a release. The mod repositories use the reusable `mod-release.yml` workflow:
pushing a matching `v` tag builds and publishes the archive.
After publication, it announces the release to `https://api.tinkerglass.org` by default.
Override the `mod-proxy` input to use another proxy, or set it to `""` to disable announcements.
The reusable workflow signs build provenance before publication; failure blocks the release.
Its calling job must grant `contents: write`, `id-token: write` and `attestations: write`.
Pin the reusable workflow to a platform commit SHA: it checks out that same commit for the
toolchain and pins its actions. GitHub Enterprise Server does not provide the required reusable
workflow identity context. Archive readers accept a release built with the same SDK major and no
newer SDK than theirs, so a minor SDK bump keeps existing releases installable from newer apps, while
a release built against the newer SDK needs an app that has it.
For example, add `.github/workflows/release.yml` to the mod repository:

```yaml
name: Release mod
on:
  push:
    tags: ["v*"]
permissions:
  contents: write
  id-token: write
  attestations: write
jobs:
  release:
    uses: tinkerglass-org/tinkerglass/.github/workflows/mod-release.yml@<platform-commit-sha>
```

A mod built against this branch's SDK (`users/dgalants/mod-split`, which carries the mod contracts and
SDK 1.1.0) uses `dmitrii-galantsev/tinkerglass-upstream/.github/workflows/mod-release.yml@<commit-sha>`
instead.

Public repositories support attestations; private/internal
repositories require GitHub Enterprise Cloud. Verify a downloaded archive against its mod
repository and the reusable builder:

```sh
gh attestation verify tinkerglass-mod.zip --repo <owner>/<mod-repo> \
  --signer-workflow tinkerglass-org/tinkerglass/.github/workflows/mod-release.yml \
  --source-digest <mod-commit-sha>
```

Verification checks the archive's digest, signing identity and source commit; the signed
provenance also identifies the Actions run. The proxy itself does not verify signatures. The web app and
the CLI do when they download a release through a proxy (`downloadProxiedMod`): the SHA-256 of the downloaded bytes must be
attested by a Sigstore bundle whose certificate GitHub Actions issued for that repository and the release tag
(`refs/tags/<tag>`), or the install is refused. Override with `--allow-unattested` (CLI) or the "Allow mods without a valid
GitHub attestation" option (web). Downloads straight from GitHub (CLI without `--mod-proxy`), mod ZIPs and local checkouts are
not attested; for GitHub they rely on the release asset digest. Any workflow in the repository can satisfy the check, so it
proves where the archive was built, not that the workflow is trustworthy.
The proxy caches GitHub provenance, SBOM and other attestation bundles by archive digest for later
verification. It checks structure and subject digest only; see
[GitHub attestations](mod-proxy.md#attestations).
The web detail page loads a release's bundles and verifies each in the browser (`host/core/src/sigstore.ts`): the
DSSE signature, the Fulcio certificate chain and the Rekor signed entry timestamp, against the pinned
Sigstore public-good trust root. Build provenance is shown as readable rows. Bundles from other Sigstore
instances (such as GitHub's own for private repositories) show as not verified. The cards' key counter is the cached
bundle count, not a verification result. The detail page applies the same identity check as installs.

## Web panels

Schema 3 mods can declare `web: { "panel": "web/Panel.svelte" }`. `Panel.svelte` is a Svelte
component that takes a `client: PanelClient` prop (`import type { PanelClient } from
"#tg/panel"`). For the packaged panel, add `web/index.html` as the Vite entry point; its script
calls `connectPanel()` from `#tg/panel` in the iframe, mounts the component with the client, and
may import shared styles from `#tg/panel.css`. Build and pack with:

```sh
./tg dev panel --dir=../tinkerglass-mod-my_mod
./tg dev pack --dir=../tinkerglass-mod-my_mod --panel="$PWD/out/panels/my_mod"
```

The client exposes `manifest`, `asset(path)`, `status()`, `getConfig()`,
`setConfig(values)`, `readData(slot)`, `writeData(slot, bytes)`, `removeData(slot)`,
`restart()`, `launch(menuIndex, args)` and `video.open/send/recv/close`. All operations are
asynchronous. `asset` reads panel files and declared `assets/` files from the installed mod;
`restart()` asks the host to confirm before reloading the goggles' UI. A panel may call every operation;
there are no per-panel permissions. Configuration keys, data slots and menu entries are limited to the mod's manifest;
data and video payloads have size limits. Video is exclusive to one panel. Close
the client when finished. See [panel.ts](../device/sdk/panel.ts) for types.

New installs store panel files on the goggles along with their indexed metadata.
The app reads panel files from the goggles for both local and remote mods.
Panels open automatically and replace generic settings and data uploads when available.
Mod metadata uses the same card as the catalogue, above a divider, with the panel
or generic settings below.
Panels have no separate open/close controls. Device access
closes when leaving the mod tab, reloading, navigating or disconnecting. Older installs without stored panels
need a reinstall; panels are never downloaded from the marketplace.
For local checkout development, put the checkout under `./mods-external` and run
`./tg web --live-reload`. Web edits rebuild the panel and reload its sandboxed iframe without
reinstalling the mod. Reloading resets panel state and closes its device session. The client
is scoped to the installed manifest. In live-reload mode only the rebuilt `index.html` is
available through `asset()`; other panel assets require an installed panel. The install bundle
rebuilds separately before it can be previewed.
Installed panels run in an opaque-origin iframe without direct WebUSB access, but **can
access the network** and use every panel operation. All panels can request screen capture;
the browser asks for consent. Only open panels from publishers you trust.
Firefox does not permit screen capture from this opaque-origin iframe; PC Display capture
therefore requires a supported browser.

**App panels.** A panel the sandbox cannot carry (Screen Cast: it claims the goggles' USB
video interface and a control link with a role itself) lives in this repository as
`mods/<id>/web/AppPanel.svelte` and is compiled into the site. It takes `{ manifest }`, may import
`#web/*` and `#core/*`, and its optional `export const handles: string[]` lists the settings it
shows itself, which the generic form leaves out. Such a mod declares no `web.panel`, so its release
archive carries no panel; the site shows the app panel for it whichever way it was installed.

Mods with generated nanopb code can declare it in `build.protos`:

```json
{
  "proto": "schema.proto",
  "options": "bridge/nanopb.options",
  "out": "bridge/gen",
  "generated": ["schema.pb.h", "schema.pb.c"]
}
```

Paths are relative to the mod checkout. The build checks that each generated file's schema
and options hash is current. Regenerate with `./tg dev proto-mod --dir=<mod checkout>`; it
requires the same nanopb generator as `./tg dev proto`.

End any temporary install before previewing or applying a persistent installation, so the
preview includes the underlying persistent mod set.

`./tg mod fetch <URL>` downloads and
validates a repository's latest stable release without installing it, adding it to the same
registry and content-addressed cache as `tg mod proxy` (default `$XDG_CACHE_HOME/tinkerglass/mods`,
or `~/.cache/tinkerglass/mods` if XDG is unset or relative;
`--proxy-dir` and `--proxy-config` select another cache/config). Credentials come from the
environment. If that cache is in use, pass `--mod-proxy=<url>` to fetch through its running
proxy instead. This registers the mod there.
Proxy credentials come from its environment, not the client.

The web app lists all mods known to its proxy and accepts GitHub repository URLs one at a time, including
repositories not yet listed. Repositories must have the `tinkerglass-mod` topic; otherwise the API, CLI and app
report how to add it. Adding an eligible repository fetches and selects its latest release.
`./tg mod list` refreshes and lists the local proxy's catalog; use `--mod-proxy=<url>` for a running
proxy, or `--proxy-dir` and `--proxy-config` for a different local cache and configuration. Sort
the list with `--sort=downloads` or `--sort=stars`.
The proxy fetches and caches each release; the app checks its identity and archive
again before use. The catalogue supports metadata search, source and maturity filters, and
an attestation filter, and sorting by name, downloads, stars, attestations or author. Download counts cover only archives
served by that proxy, not GitHub or other proxies. Missing star counts are omitted. Remote cards link to
the repository and listed release; select a mod's title for its full metadata and highlighted manifest.
The catalog groups cached releases by repository and offers only non-yanked versions compatible with this site's
tinkerglass bundle. The selected tag is pinned for the install preview; mod dependencies and conflicts are checked
when preparing the plan. A proxy caches releases when they are requested or explicitly announced, not by enumerating
GitHub releases.
Remote detail URLs identify the release as `/mod/<host>/<owner>/<repo>/<tag>`; local checkout URLs
use `/mod/local/<directory>` (or `/mod/local` for a checkout at `mods/`). Installed
mod details require the goggles to remain connected in the app. The bundled proxy supports only github.com; the host-keyed
proxy API can add other adapters later.
On a local development server, select Marketplace to manage remote or ZIP mods, or Local
development to try checkout mods. Marketplace plans use only the platform from the local bundle.
The review
shows the final mod changes and warns about experimental mods and third-party releases or ZIPs.
`./tg web` starts a local proxy. Static sites default to `https://api.tinkerglass.org`.
To use another proxy, pass `--mod-proxy=<url>` to `./tg web --build` or set `VITE_TG_MOD_PROXY`
at build time. Relative URLs resolve under the site's base path; the site must route them to a proxy
configured with the matching `--prefix`.
Trust the proxy operator: the proxy supplies release identities and digests, so archive checks
detect corruption but do not independently authenticate the publisher.

Proxy credentials are configured on the proxy server, not in the browser. The proxy has no
client authentication: anyone who can reach it can announce arbitrary repository paths, trigger metadata lookups and
fetches for topic-tagged repositories using configured forge tokens, and list or download any cached private releases
those tokens can read. Keep a token-enabled proxy on a trusted network; do not expose it publicly if
private releases must remain private. See [proxy configuration](mod-proxy.md#configuration).

`./tg mod installed` reads the current installed set and shows each mod's release source and
digest, or marks it as legacy when no release metadata was indexed. Invalid or unreadable
metadata is an error, not a legacy classification.

Preview a complete marketplace selection without changing the goggles:

```sh
./tg dev build --core-only
./tg mod plan --bundle=out/tinkerglass-0.1.1.zip https://github.com/owner/tinkerglass-mod-my_mod
./tg mod plan --bundle=out/tinkerglass-0.1.1.zip --remove=old_mod
./tg mod plan --bundle=out/tinkerglass-0.1.1.zip --updates
./tg mod plan --bundle=out/tinkerglass-0.1.1.zip ./tinkerglass-mod.zip
./tg mod plan --bundle=out/tinkerglass-0.1.1.zip --updates --temporary
```

Replace the example bundle name with the build output. URL arguments select the latest release;
without a URL an installed mod stays pinned to its exact release and is downloaded by tag.
`--updates` checks the latest release
for every installed repository-sourced mod; it cannot be combined with URL or ZIP arguments.
An update fails if a repository's latest release changes its mod ID; select that repository explicitly instead.
The web app also accepts ZIP files alongside repository URLs. ZIP mods are validated, and their
unpacked device files, metadata and panel assets are installed on the goggles. Later plans and
panels read those files from the goggles; no automatic update source is inferred. ZIPs may contain
prereleases. Check the ZIP's origin: its contents are not publisher-authenticated.
If a release
is unavailable or incompatible, the preview fails rather than falling back to an older version.
Each legacy mod must be explicitly
removed or replaced by a repository URL or ZIP. The preview reports source changes, validates the whole
selection and never installs it. To install, repeat the same arguments with `mod apply` and the full
`--confirm=<digest>` printed by the preview. Add `--temporary` to both commands to try the
selection until restart; temporary installs do not arm boot start. A changed installed set,
platform, release, firmware, boot-start state or install target invalidates the confirmation.
The web app downloads releases for its preview and
requires a separate confirmation click. The new download path has not yet been validated on
hardware or with a real private repository.
The preview shows mod authors' declared behavior, not a sandbox or verified permissions list;
device-native mod code runs with device privileges.

## mod.json

```json
{
  "schema": 3,
  "id": "my_mod",                       // 2–32 chars, [a-z0-9_]; non-official mods: <owner>_<name>
  "name": "My Mod",
  "version": "1.0.0",
  "sdk": "^1.0.0",
  "summary": "One sentence for the install list.",
  "description": "Longer text for the details and the mods page.",
  "authors": [{ "name": "you", "email": "you@example.org",
                "github": "https://github.com/example", "website": "https://example.org" }],
  "license": "AGPL-3.0-or-later",
  "links": { "source": "…", "homepage": "…", "issues": "…",
             "companions": [{ "label": "PC app", "url": "…" }] },
  "platforms": { "zv902": "1.0.1600" },
  "requires": { "core.menu": "^1.0.0" }, "conflicts": {},
  "default": false,                     // preselected at install
  "maturity": "stable",
  "capabilities": ["what it does, in plain words"],
  "build": {
    "preload": { "src": ["*.c"], "libs": [], "cflags": [] },
    "bins": { "my_tool": { "src": ["tool/*.c"], "libs": ["m"], "use": ["ui"] } }
  },
  "assets": ["assets/*"],               // installed to mods/<id>/assets/
  "menu": [{ "label": "My Tool", "subtitle": "…", "icon": "assets/icon.rgba",
             "run": "my_tool", "args": ["-x"], "priority": 300,
             "kind": "app", "in_settings": "Open" }],   // app | toggle (+ "state") | action | hidden;
                                           // in_settings: a first row on the mod's Settings page that starts the app
  "config": { "enabled": { "type": "bool", "label": "On", "default": true },
              "tone": { "type": "enum", "label": "Tone", "default": "Soft", "options": ["Soft", "Bright"], "live": true },
              "speed": { "type": "int", "label": "Speed", "default": 3, "min": 1, "max": 10, "step": 1 },
              "style": { "type": "enum", "label": "Style", "default": "Calm", "options": ["Calm", "Lively"] } },
  "data": { "image": { "label": "Picture", "accept": "image/*", "file": "pic.jpg", "max_kb": 2048 } },
  "home": { "glyph": "settings", "idle": "Off", "card": true, "footer": "Mine" },  // see Home below
  "web": { "panel": "web/Panel.svelte" }
}
```

- Authors have a required `name` and optional `email`, `github`, `x`, `mastodon`, `website`
  and `discord`. Social fields are HTTP(S) URLs. Schema-3 readers also accept legacy author
  strings.
- Schema 3 requires a nonempty `platforms` object and rejects the old `firmware` field.
  Each key is a DJI internal platform ID (`zv902` for Goggles 3); its value is a SemVer range
  of the official firmware versions supported there, like `requires` and `conflicts`
  (`"1.0.1600"`, `">=1.0.1600 <2.0.0"`). Firmware versions are compared without leading
  zeros (`01.00.1600` is `1.0.1600`). Installation is blocked unless the platform is listed
  and its range matches; an unknown firmware version also blocks installation. Offline
  previews warn that compatibility is unchecked.
  For now, platform matching uses this build's target in `contract/device.json`, not device detection.
  Schema 2 retains its optional `firmware` array and warning-only behavior.
- `maturity` is `stable` (default), `alpha`, `beta` or `eol`. Alpha and beta use the existing
  experimental opt-in; end-of-life mods are not selected by default and trigger a warning.
  Schema 3 rejects `experimental`; replace `true` with `maturity: "alpha"` and `false` with
  `maturity: "stable"`. Schema 2 retains `experimental`.
- `int` settings are sliders on the goggles and in the app (`min`, `max`, `step`, optional
  `unit` such as `"%"`).
- `string` settings are text fields in the app (the goggles' settings app leaves them out); with
  `"secret": true` (a password) the app's field is a password field and `tg config` hides the
  value unless `--show-secrets`. That only masks it: the config file holds it in plain text,
  mode 0644, readable by any process on the goggles (and over ADB).
- `config` keys land in `/data/tinkerglass/config/<id>.conf` as `key=value` (`bool` →
  `1`/`0`), only those someone set. Read them with `host->cfg_get()`: it returns the stored value
  checked against your `config` (an unknown choice or a bad number gives the default, numbers stay
  in range) or the default, so a mod needs no defaults or fallbacks of its own. It reads the file
  each time: call it when you use the value. Settings belong on the goggles (see architecture.md):
  the settings app renders this schema there; the web app shows it as a form too. On the goggles,
  `"live": true` saves the field immediately; other fields wait for Back or Apply. Only a changed
  non-live setting needs a UI reload. Export `void tg_mod_changed(int what)` to hear of changes: the
  loader calls it (on its watcher thread, a few hundred ms after the change) with
  `TG_CHANGED_CONFIG` for new settings and `TG_CHANGED_DATA` when a file in your data folder was
  added, replaced or removed (the Sounds and Background mods do).
- A program with `"use": ["ui"]` gets the UI toolkit (`device/lib/ui/tg_ui.h`): it owns the
  screen and the buttons while open, draws into a canvas, and gets keys by name. Preview its
  screens on the PC: build it with `-DTG_HOST` (see `device/core/settings/test`), run it with
  `TG_UI_KEYS=OK,DOWN,…` and `TG_UI_DUMP=/tmp/f-%02d.ppm`.
- Other SDK libraries for `use`: `nanopb` (protobuf runtime) and `usbvideo` (the USB video
  interface as a byte stream, one program at a time: `device/lib/usbvideo/tg_usbvideo.h`).
  `use` is for programs (`build.bins`); a preload cannot have it.
- `data` slots appear as uploads in the app and land in `/data/tinkerglass/data/<id>/<file>`.
- The More menu shows only the core entries (Tinkerglass, and entries a preload adds with the
  menu service); the mods' `menu` entries are in the Tinkerglass console's Apps category, by
  `priority` (lower = higher up). `kind` says how:
  `app` (default) is a row with `›` that starts the program and closes the console (the program
  shows its own screen); `toggle` is a switch that starts the program and stays, on while the pid
  in the run-root file `state` (e.g. `my_mod/tool.pid`, the pid alone or a `pid=` line) lives.
  Both directions run the same program with the same `args`: it reads `state` itself, stops the
  running one when it is on, starts otherwise, and writes or removes `state` to match (the switch
  follows `state`, not the press);
  `action` is a button that starts the program; `hidden` is not listed (for launch requests from
  `tg` or the app).
- Menu entries start `mods/<id>/bin/<run>` with fork/exec (no shell), in their own session,
  without `LD_PRELOAD`, with `TG_MOD_ID`, `TG_RUN_DIR`, `TG_DATA_DIR`, `TG_CONFIG_FILE` and
  `TG_RUN_ROOT` set, and `TG_LAUNCHED_BY`: `menu` for a press on the goggles (a tap in the More
  menu, or a row in the console's Apps), `request` for any other launch request (`tg dev open`, the
  control link's launch, `tgd`), so an app can tell a press on the goggles from a host's start.

## A mod's own contract

The platform contract (`contract/device.json`, generated into `tg_contract.h`) names what tgd, the
loader and the core modules use. Values only your mod uses (its file names, timeouts, a stock path
only it touches) go in `contract.json` next to `mod.json`, as blocks of named values
([schema](../contract/mod-contract.schema.json)):

```json
{
  "my_mod": { "state": "my_mod.state", "poll_ms": 250 },
  "limit": { "my_mod_frames": [1, 2, 4] }
}
```

`./tg dev build` and `./tg dev pack` generate `gen/tg_<id>_contract.h` in the mod's directory from
it, one `#define TG_<BLOCK>_<KEY>` per value (an array also gets `_COUNT`), and add `gen/` to the
include path of every unit; `#include "tg_<id>_contract.h"`. A name the platform header already
defines is an error, so a mod cannot shadow a platform value. Commit the generated header (CI checks
it is current); TypeScript imports the JSON. Keys starting with `$` are comments. Another mod's
values are not yours to include: a mod that talks to another copies the few values of that
interface into its own contract and pins the other mod's version in `requires`.

## Home

The Tinkerglass console (core.settings) opens on the category rail: Home on first use, the last
category thereafter. Home is read-only: status cards, rows from mods that declare `home`, devices
and viewers when present, and recent errors. OK on an error opens its line in Logs. Switches
belong in Apps and Settings. The rail has a LIVE footer and Logs has a source pill per log.
core.display draws pills by DJI's own readouts. None of it knows a mod by name: a mod
gets each part by declaring it in `home` and writing a status file. The limits (`cards`, `mods`,
`devices`, `errors`, `footer`, `logs`, `sources`, `pills`, `peers`) and the glyph names are in
`contract/device.json` `home`.

```json
"home": {
  "order": 10,                 // place on Home, the footer and among the pills; lower first (default 500)
  "glyph": "display",          // signal router wifi cast display picture person devices fault settings
  "status": "status",          // the file in run/<id>/ the mod writes (default "status")
  "idle": "Off",               // the reading while there is no live status
  "hint": "Switch it on",      // the line under it
  "card": true,                // a card at the top of Home
  "footer": "Mine",            // a line in the rail's LIVE footer, with this label
  "pills": ["display", "person"],            // pills by DJI's readouts; these glyphs in grey while idle
  "logs": [{ "label": "Mine", "file": "my_tool.log" }]   // files in run/<id>/ for the Logs screen
}
```

A mod without `home` has no Home row. The row's label is the first menu entry that is not hidden
(else the mod's name). Rows past `mods` collapse into "N more mods".

The status file is `key=value` lines, written whole ([device/sdk/tg_status.h](../device/sdk/tg_status.h):
`tg_status_store` renames a temporary file over it) and only when it changes, since `run/` is on
flash. core.settings and core.display only read it:

| Key | |
|---|---|
| `pid`, `start` | the writer; the file counts only while that process lives (`start`: field 22 of its `/proc/<pid>/stat`, against a reused pid). Without `pid` it counts until it is removed, also in later sessions (`run/` is on flash and nothing clears it) |
| `tone` | `grey`, `green`, `amber`, `red` or `blue`: the dot, the card, the footer |
| `value`, `detail` | the reading and the line under it (card; row as `value · detail`) |
| `short` | the footer's word |
| `tag`, `glyph`, `level` | the card's chip, a glyph instead of the declared one, the signal glyph's bars (0 to 4) |
| `pill` | `<glyph> <tone> <count or -> [<level>]`, one line per declared pill, in order |
| `device`, `viewer` | `<address>\t<name>`: a device on a network the mod runs, someone watching (`<name>` then says how, e.g. `50 fps`); rows of the same address merge |

The log files are plain lines (`<number> <text>` drops the number) or tinkerglass.log's format;
lines with "error", "fail", "cannot" or "refus" count as errors, "warn", "weak", "stale" or "retry"
as warnings. [mods/template](../mods/template) declares a row and writes its status from the stock
UI; mods/pcdisplay writes one while its bridge serves a PC. The host tests in
`device/core/settings/test` run the console with fake mods that are on Home only by declaring it.

## Code inside dji_glasses

```c
#include "tg.h"
TG_MOD("my_mod");

int tg_mod_init(const tg_host *h) {           /* called once, in preload order */
    char v[8] = "";
    h->cfg_get(NULL, "enabled", v, sizeof v);     /* the default when it is not set */
    int on = v[0] == '1';
    TG_LOG(h, TG_INFO, "ready, enabled=%d", on);
    const tg_menu_api *menu = h->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    /* menu->add(&(tg_menu_item){ ... .on_select = fn }) */
    return 0;                                  /* < 0: counts as failed, start unhealthy */
}
```

Rules:

- Everything happens in `tg_mod_init`; no constructors (their order is undefined).
- Hooks run on the UI's threads: no blocking I/O, no sleeping, no locks the UI might hold.
- Interposed functions (`open`, `ioctl`, …) must also work in processes where `tg_mod_init` was
  never called: `dji_glasses`' children inherit `LD_PRELOAD`. Resolve the real function lazily.
- Mods interposing libc functions build with `"cflags": ["-U_FORTIFY_SOURCE"]`.
- Paths come from `h->path()`; never hard-code device paths.
- Log with `TG_LOG`; the log is shared, rate-limited and shown in the app.

Services: `menu` (`tg_menu_api`: add/remove entries with a callback) and `display`
(`tg_display_api`: frame count, GUI plane, whether the GUI is hidden). An app that shows its own
picture on a video plane takes the GUI lease: create and `flock(LOCK_EX)` the file
`$TG_RUN_ROOT/display/gui_hide` and keep it locked while showing (see the PC Display bridge).
Its one line is `<pid> [alpha=N] [keys=C,C...]`, rewritten in place (same length) when it changes:

- `alpha=0` (the default): the UI is hidden and gets no buttons; the app reads them itself.
- `alpha` 1–255: the UI is shown at that opacity over the app's picture (its home picture is
  suppressed), and it gets the buttons, except the `keys` (Linux key codes, e.g. 28 OK, 158 Back)
  while it is not busy. `display/ui_busy` exists while the UI shows something that needs its
  buttons (its menu, a panel, a quick bar, a dialog); the app ignores its keys then too.

`display/gui_hidden` acknowledges: it appears once the lease is applied and reads `alpha=N`.

## Shared hardware: the hub

Hardware that has room for one user belongs to the hub (`core.hub`, a core process `tgd` runs
with every session), not to a mod. A program uses it as a client through
[`device/sdk/tg_hub.h`](../device/sdk/tg_hub.h) (header only; include it, link `-lm` if you
use `tg_hub_imu_ypr`). Today there is one topic, the head IMU (`TG_HUB_TOPIC_IMU`): the MCU's
attitude at 100 Hz as a unit quaternion, no drone needed.

```c
#include "tg_hub.h"

tg_hub_welcome w;
int st, fd = tg_hub_open("my_mod", &w, &st);        /* $TG_RUN_ROOT/hub/hub.sock, HELLO */
if (fd < 0) { /* tg_hub_strerror(st): no session, other protocol version, too many clients */ }
tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU);              /* the first subscriber starts the MCU */
tg_hub_msg m;
while (running && tg_hub_recv(fd, &m, 100) >= 0) {  /* 1 = message, 0 = timeout, -1 = hub gone */
    if (m.hdr.type == TG_HUB_SAMPLE && m.hdr.topic == TG_HUB_TOPIC_IMU) {
        float yaw, pitch, roll;                      /* degrees: + right, + up, + right ear down */
        tg_hub_imu_ypr(&m.u.imu, &yaw, &pitch, &roll);
    } else if (m.hdr.type == TG_HUB_EVENT) { /* unavailable now / provider failed: it retries */ }
}
tg_hub_close(fd);                                    /* unsubscribes; the last one stops the MCU */
```

Rules:

- Subscribe only while you need the data, and keep reading: the hub never waits for a client;
  what you don't read in time is dropped for you (the gap in `m.hdr.seq` says how much).
- Closing the socket, also by crashing, unsubscribes. Never switch the MCU stream yourself:
  the hub owns it and stops it on every exit path (docs/architecture.md).
- `-1` from `tg_hub_recv` means the hub went away (it is restarted by `tgd`): open again after
  a second. One connection per thread.
- Yaw drifts and has no fixed zero: use it relative to a moment you choose. Pitch and roll are
  gravity-referenced.
- Clients started from the ADB shell (`su`) reach the hub's socket: sessions run permissive.
- Recovery by hand: `tinkerglass_hub -Z` sends the MCU stop unless a hub runs (`-f` forces it).

New providers (screen grant, buttons) come through this repository as part of
`core.hub` (`device/core/hub/hub.h`); their topics will appear in `tg_hub.h`.

## Test

```sh
./tg dev build --only=my_mod      # compile, ELF dependency check, size budget
./tg dev push my_mod              # RAM install (ask before running on someone's goggles)
./tg logs -f --mod=my_mod
```
