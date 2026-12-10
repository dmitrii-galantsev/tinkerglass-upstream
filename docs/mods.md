# Writing a mod

A mod is a folder `mods/<id>/` with a `mod.json` and its sources. Start from
[mods/template](../mods/template). The build compiles it with the Android NDK (bionic, API 28)
and puts it into the bundle; the app and `./tg` install it.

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
| A web panel | `web.panel` | first-party only |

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

What each SDK and core module version adds, so a mod can require it in `sdk` and `requires`, is in
[CHANGELOG.md](../CHANGELOG.md).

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

A repository release can provide multiple mod archives to the proxy as `tinkerglass-mod.zip` or
`tinkerglass-mod-*.zip` assets. Their manifest IDs identify mods; their SHA-256 digests distinguish
variants of the same mod. Every manifest version must match the repository tag. Clients must select
and validate a compatible variant; the proxy does not select by platform or firmware. Publishing
and client integration for these multi-archive releases are not provided here.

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

The [mod proxy](mod-proxy.md) (`./tg mod proxy`) caches releases of GitHub mod repositories; no client
uses it yet. Its GitHub tokens are configured on the proxy server. The proxy has no client authentication: anyone who
can reach it can announce arbitrary repository paths, trigger metadata lookups and fetches for topic-tagged
repositories using configured tokens, and list or download any cached private releases those tokens can read. Keep a
token-enabled proxy on a trusted network; do not expose it publicly if private releases must remain private. See
[proxy configuration](mod-proxy.md#configuration).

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
  "web": { "panel": "web/Panel.svelte" } // first-party mods only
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
- `"when": { "mode": "ap", "hotspot_5g": [true] }` shows a setting (on the goggles and in the
  app's form) only while each named setting of the same mod holds that value or one of the listed
  ones, as currently edited. It may name up to four other `bool`, `enum` or `int` settings; values
  are typed like them. A hidden setting keeps its value.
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
  added, replaced or removed (`mods/sounds` and `mods/background` do).
- A program with `"use": ["ui"]` gets the UI toolkit (`device/lib/ui/tg_ui.h`): it owns the
  screen and the buttons while open, draws into a canvas, and gets keys by name. Preview its
  screens on the PC: build it with `-DTG_HOST` (see `device/core/settings/test`), run it with
  `TG_UI_KEYS=OK,DOWN,…` and `TG_UI_DUMP=/tmp/f-%02d.ppm`.
- `tg_ui_present` converts and copies the whole canvas. An app that redraws only part of it
  calls `tg_ui_present_rects(ui, boxes, n)` with the boxes that changed since its last present
  (clipped, grown to even coordinates); only those rows are converted and copied. Host builds run
  with `TG_UI_CHECK_RECTS=1` abort, naming the first pixel, when the canvas differs from what the
  declared boxes say.
- An app that draws its own screens (not `tg_ui_pane`) can say what they show, so `tg ui` and
  `tg mcp` drive it without a screenshot: `tg_ui_report_screen(ui, &r)` with `r.screen` (its name
  for the host, e.g. `"hunt"`), `title`, `note`, `sel` and `rows` (label, value, a
  `tg_ui_item_kind`, a choice's `options`, a slider's `min`/`max`, `danger`), and
  `tg_ui_report_fields(ui, fields, n)` for live `key=value` readings (level, bearing). Labels and
  values are what the screen shows, so the host's `set <row> <value>` and `<row>=<value>`
  predicates work on them. Report both once a frame, the fields right after the screen (another
  screen drops them); a change is written at the next present or key wait, the live fields alone
  at most four times a second. While no host asks (`tg_ui_report_wanted(ui)`, check it before
  building your strings) nothing is formatted or written, so a 60 fps app pays nothing. The
  format is `docs/dev.md` "Driving the UI"; Fox Hunt (`mods/foxhunt/app/fh_report.c`) is the
  example, and its README has the host commands.
- Other SDK libraries for `use`: `nanopb` (protobuf runtime) and `usbvideo` (the USB video
  interface as a byte stream, one program at a time: `device/lib/usbvideo/tg_usbvideo.h`).
  `use` is for programs (`build.bins`); a preload cannot have it.
- `data` slots appear as uploads in the app and land in `/data/tinkerglass/data/<id>/<file>`.
- The More menu shows only the core entries (Tinkerglass, and entries a preload adds with the
  menu service); the mods' `menu` entries are in the Tinkerglass console's Apps category, by
  `priority` (lower = higher up). `kind` says how:
  `app` (default) is a row with `›` that starts the program and closes the console (the program
  shows its own screen); `toggle` is a switch that starts the program and stays, on while the pid
  in the run-root file `state` (e.g. `my_mod/tool.pid`, the pid alone or `pid=` and `start=` lines from `tg_status_self`) lives.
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
| `pid`, `start` | the writer; the file counts only while that process lives (`start`: field 22 of its `/proc/<pid>/stat`, against a reused pid). Without `pid` it counts until it is removed, also in later sessions (`run/` is on flash and nothing clears it). Begin the file with `tg_status_self`'s lines: with `pid` alone, a later process that gets the same pid after a crash or power cut revives it |
| `tone` | `grey`, `green`, `amber`, `red` or `blue`: the dot, the card, the footer |
| `value`, `detail` | the reading and the line under it (card; row as `value · detail`) |
| `short` | the footer's word |
| `tag`, `glyph`, `level` | the card's chip, a glyph instead of the declared one, the signal glyph's bars (0 to 4) |
| `pill` | `<glyph> <tone> <count or -> [<level>]`, one line per declared pill, in order; the glyph `-` leaves that pill out (it takes no place by DJI's readouts) |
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
- `alpha` 1–254: the UI is shown at that opacity, as a whole layer, over the app's picture.
  `alpha=255` shows it as the stock UI draws it: opaque controls, the app's picture through its
  transparent parts. In both cases its home picture is suppressed, and it gets the buttons, except the `keys` (Linux key codes, e.g. 28 OK, 158 Back)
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
