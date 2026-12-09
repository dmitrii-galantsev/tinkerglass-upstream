# Safety

The goggles have no recovery partition and no known way to reflash them. "Bricked" means they no
longer boot. The known ways to get there: writing `/system` (dm-verity with
`restart_on_corruption`), corrupting a boot-critical file on `/vendor` (SELinux policy, init `.rc`,
libraries loaded at boot), raw partition writes, or touching the boot slot or bootloader.
Everything below is designed around avoiding those, and around always getting back to the stock
menu.

## Invariants

| # | Invariant | Enforced by |
|---|---|---|
| I1 | We write only `/vendor/tinkerglass/**` (including the fixed `boot.rc`), `/data/tinkerglass/**` (and the removal of `/data/vendor/tinkerglass/**`, where versions up to 0.3.0 kept it), and exactly the two boot-trigger files in `/cache/upgrade_test/`. No stock file is changed, so there is nothing to back up or restore. One bounded exception: the network mod creates `/data/misc/wifi/wifi_board_config.ini`, the file the Wi-Fi driver reads at load, only when it is missing (DJI's `dji_network` has not created it yet), as a copy of the stock `/vendor/firmware/wifi_board_ww.ini` (what `dji_network` copies there itself); an existing file is never replaced or changed. | `tgd commit` writes only below the version dir plus `boot.rc`; index paths are validated; `boot.c` writes only the trigger pair; `mods/network` `board_ini()` (create-if-missing with `link()`, never over an existing file, never the directory); tests |
| I2 | No code of ours runs in `init`, `dji_sys`, `dji_network`, `adbd`, `dji_upgrade`. | the loader does nothing outside `dji_glasses`; only `tgd` sets `LD_PRELOAD`, only for `dji_glasses`; apps get none; `core.display`'s `read`/`ioctl` interposers are inactive in any process where it was not initialised (`dji_glasses`' children may inherit `LD_PRELOAD`); the boot trigger is one fixed command line that runs in `start_dji_system`'s domain and only calls `setprop` |
| I3 | Every failure of our code ends with the stock `dji_glasses` running. | `tgd` supervisor; tests |
| I4 | Missing or unreadable state means "not armed" / "paused". | `tgd boot`; tests |
| I5 | Only commit, cleanup (`finalize`/`settle`), rollback (`rollback`/`revert`) and uninstall remount `/vendor` read-write. They check the read-only remount on exit. | `vendor_ro()`; tests |
| I6 | State files are written atomically (tmp, fsync, rename, fsync dir). | `tgc_write_atomic` |
| I7 | Bounded flash writes: ring log of 2 × 256 KiB, rate-limited; no per-frame files. | `tgc_log` |
| I8 | One kernel-memory write per boot, only after every boot gate of `tgd boot` has passed (kill switch, boot mode, firmware build unchanged since install, BACK bypass, attempt ladder): it clears the enforce byte of `selinux_state` through `/dev/mem`, only at a firmware-matrix address whose word has the expected signature. A bypassed or skipped boot writes nothing. A failed switch (no address matches, `/dev/mem` not openable or mappable) starts no session, keeps the stock UI and counts as a failed start, so the attempt ladder pauses boot start after repeated failures (`last_boot`: "skipped: SELinux switch failed"). A host switches a stock-booted unit the same way (busybox `devmem`) once, when its ADB connection opens, independent of those gates (a BACK-bypassed unit is switched when a host connects); a reboot resets it. Where no address matches, the host writes nothing and refuses what needs permissive; the kill switch (`never`, a state file) is still tried (host-tested only). | `tgd` `selinux.c`, called once in `session.c` after the gates; addresses from `contract/firmware.json`; tests |
| I9 | Every directory has the mode and label the contract gives it (`contract/device.json` `tree`), however it was created first. tgd creates and repairs them at commit and at every start, with umask 022; host code creates only the upload stage (with the same mode). Symlinks in the tree are refused, never followed. | `device/runtime/tgd/tree.c`; tests |
| I11 | The USB mode changes the gadget only through init (`boot.rc` actions on `dji.tinkerglass.usb` and `sys.usb.config`), only in a boot session after every boot gate (BACK bypass included), and only once `tg-usbd`'s endpoints exist; if it does not bind, the previous mode comes back. DJI's functions are linked unchanged and never opened (no `ep0` of theirs, no `bulk4` access); our extra `none` action removes our links, so DJI's own modes come back clean. | `tgd` `usb.c`, `boot.rc`, `tg dev build`'s check of `boot.rc` against the contract; validated on hardware |
| I10 | The MCU head-attitude stream is switched only by the hub's IMU helper and stopper, with only the two fixed payloads, and every way the stream ends sends the stop (a forgotten stop writes a router error per packet into `/blackbox`: unbounded flash writes). | `core.hub` (`mcu.h` has no other command; the helper stops on unsubscribe, hub exit and hub death; the hub's stopper after a helper death; the `run/hub/imu_on` marker checked at every hub start and by `tgd` at the end of a session); tests |
| I12 | The O4 radio is changed only in its RAM, only by the `analog` mod's service, and only where the radio's firmware has the expected words. The program added there has no command to transmit. Every way out of analog, a crash of the picture and a killed service included, restarts the radio with DJI's firmware; a power cycle does too. | `mods/analog/view/service.c`, `load.c`, `hook/hook.c`; `mods/analog/test/service.test.ts` |

## Analog recording and flash writes

A successful stock Record action changes a request in the session's run
directory. The viewer copies complete fields into a bounded RAM queue, not per-field files on internal storage.
Only the writer thread touches the card during a take. The writer opens the existing media directory on FAT/exFAT, keeps its directory
descriptor across writes and never opens a DJI movie for writing. The only directories it creates are
`TINKERGLASS/ANALOG` and its parent at the card's root, after checking that the root is FAT/exFAT; nothing inside
`DCIM`. Own takes and unpaired fields go there, with names that are not DCF-shaped. It creates its files
exclusively. If the filesystem cannot rename without replacing an existing file, the fields keep their standalone
name. An existing sidecar is not changed.

The writer checks for 2 GiB of free space before creating a file and again at the two-second data-sync interval.
An I/O error ends the take; short final fields can be discarded during export. The sync interval is not a bound
on data loss after power failure. If a DJI clip does not appear within ten seconds or its size stops changing for
three seconds, the fields recording ends without asking DJI to stop.

In the experimental standalone modes, no DJI movie is expected. The Record button requests raw fields without
starting DJI's DVR; in `H.264 full rate` the sidecar asks for a conversion after the take. The writer acknowledges
the request after the first field and holds its lock until the take has drained; a button press cannot switch to the
DVR during that drain. On FAT32 a take goes on under the next number before its file reaches 4 GiB
(`analog_rec_part_mb`).

**Conversion after the take.** A separate process (`analog_view convert`, started by the analog preload) turns
the takes whose sidecar says `convert=1` into MP4s, one at a time, with DJI's OMX AVC encoder. The card is its
queue: no queue file is written to internal storage. It runs only while nothing records (DJI's DVR idle, no take of
ours, draining included), no O4 aircraft is armed and the card folder is there; every Record press tells it to stop
before DJI's handler runs, and it exits within a picture. Its socket to the UI closing ends it, so it never outlives
the session. It writes `TAKE-nnnn.MP4.part`, syncs it, reads it back with its cached pages dropped and checks it box
by box (one key-first fragment after another, the number of pictures and their total duration against the fields)
before the rename to `.MP4`, then appends `video=` and `converted=` to the sidecar and syncs it. Only then, with
`keep_raw` off (the default since 2026-12-09), are the raw fields deleted; that check is the only guard before a
deletion. A failed check keeps the raw fields and adds a `convert_failed=` line;
after three the take is left alone. A stopped or killed conversion goes on from the last fragment it published.
Flash writes on internal storage: the converter's lock file once per start, `service.log` (the converter cuts it at
`log_bytes` when the analog service does not run), and Home's status file, which progress
alone rewrites at most every two seconds (`analog_convert_status_s`); a 30 s take is 10 to 20 rewrites.

**Validated on the host:** standalone naming and timing, the folder outside `DCIM`, the parts of a long take, the
conversion queue, tries and given-up takes, the hold after abnormal runs and the kill after 15 s of silence, the MP4's picture times against `tg analog-export`'s timeline (NTSC and PAL, with holes), the
check before deletion (truncated file, unpublished fragment, wrong sample size, count or duration), the order of
sidecar sync and deletion, a stop within 300 ms, a kill and the resume after it, a full card, the stop at a press
before DJI's DVR starts, and Home's rewrite floor.

**On Goggles 3, NTSC R2, live picture, 20 MHz, exFAT card (2026-12-09, RAM push, SELinux permissive):** six raw
takes of about 38 s: 0 fields lost in five, 2 in the first (the one that made `TINKERGLASS/ANALOG`); ring peak
16 to 27 of 32 once the sidecar's sync moved to the first periodic sync (28 to 32 while it was synced at the start);
total CPU 90 to 92% with Wi-Fi joined and one cast viewer (85% idle), live view 29.9 fps on average, the viewer
29.9. Two takes made with Record and converted after it: with the cast and a viewer, 2264 pictures in 88.6 s
(0.43x real time), the converter 20 to 26% of a core, total CPU 94 to 95%, live view 30.0 (lowest 2 s sample
29.76), viewer 29.9 to 30.0, memory available 66 to 72 MB; without the cast, 2156 pictures in 60.4 s (0.60x),
converter 30 to 32%, CPU 90%, live view 29.98 (lowest 29.76). One of those MP4s checked on a PC: 2156 frames for
2156 fields, 35.969 s (= 2156 x 1001/60000), `ffmpeg -xerror` clean, 640x480 4:3. The directory sync on exFAT worked
(no take failed its first try). DJI's `dcf.file_no` stayed 1763 across eight `TAKE-` takes. The card reported
exFAT (`f_type` 0x2011bab0), so no take is split. When the first conversion ended, the analog stream broke once for
769 ms and the picture restarted (radio.log; such breaks also happen without us, 22 in its history, so the link to
the converter is not proven). **Not validated on hardware:** DJI's DVR beside a conversion, a take started during a
conversion and the resume, killing the converter or the writer, a real power loss (the card's write cache), PAL,
SELinux enforcing, conversion with analog off, the film pill and Home lines on screen, FAT32 parts.

**Earlier hardware runs (live H.264 during the take, since removed).** On Goggles 3, NTSC, 20 MHz, Wi-Fi joined,
one network cast viewer (2026-12-09): the H.264 mode made playable MP4s but dropped 182 of 843 and 240 of 797 fields;
raw kept all 662. Later the same day, with the encoder opened before the take and the MP4 written from its own
thread, two H.264 takes kept every field (2130 and 1393 pictures, encoder 41% of a core, 75 MB/min), raw 1196 of
1196, live view 29.8 fps on average. In round 5, under a cast with a viewer, H.264 takes lost 0 to 16 fields each
while raw lost none: the reason live H.264 was removed. The REC sign's time ticks with our own take through
`DeviceMiscLiveviewRecordTime_Push`. Our `TGA_nnnn` files in `DCIM/100MEDIA` made DJI set its clip counter
(`dcf.file_no` in `/data/media_file2_setting.json`) to 1: the reason own takes moved to `TINKERGLASS/ANALOG`.
Album playback, power loss and PAL have not been validated.

## Recovery ladder

| Level | Trigger | Needs | Result |
|---|---|---|---|
| 1 | `dji_glasses` crashes | nothing | restarted; 3 crashes in 120 s → stock menu |
| 2 | the start never becomes healthy (35 s) | nothing | stock menu; the log names the suspected module |
| 3 | 2 boots in a row that never became healthy: not healthy, a crash loop, a hang, or anything that ends the boot within the 35 s before the health check (a power cut, a switch-off, a kernel panic); a stop, reboot, power-off or update from a host never counts | nothing | boot start pauses until re-armed |
| 4 | tap BACK repeatedly from power-on until about 25 s in (the stock menu shows from ~10 s, `tgd boot` looks for BACK at ~17–20 s; under enforcing it sees key events, not a held key, since the policy blocks `EVIOCGKEY` and the keys have no autorepeat) | the goggles | stock menu for this boot |
| 5 | the app: Stop, start at power-on off, Uninstall; `tg boot never` (the kill switch: no start at all, also refused from the host, until `tg boot on` or `off`) | PC/phone + USB | stock menu |

**Health** = 35 s after start, the `dji_glasses` that `tgd` started is still running and the loader
reports that every expected module initialised. Frames pushed by the UI are logged but not
required: with the screens off (presence sensor) the UI may not render. A boot session counts
as a boot attempt until it is healthy or a host stops, reboots, switches off or updates it. After
the health check, everything `tgd` sees falls back by itself; what ends a boot with none of our
code left to notice (a panic, a hang, a power cut) no longer moves the ladder. Such a failure
(see Known gaps) would loop without pausing boot start, but each boot runs long enough to turn
tinkerglass off on the goggles (the settings menu), from the app, or with BACK at power-on.

**Suspect** = the module whose `tg_mod_init` was running when the process died (breadcrumb), else
the library that contains the crash address (best effort, recorded by the loader's signal
handler).

## Boot start (opt-in)

On fw 01.00.1600 init reads no rc from writable storage: it parses `/init.rc`,
`/init.environ.rc`, `/init.devtmpfs.rc` and `/system/etc/init` only. It does run a caller-controlled command line, though: `product_debug_config` runs
`start_upgrade_test.sh -r` on every boot, `upgrade_test load_cmd` reads
`/cache/upgrade_test/upgrade_info` and `UP_INFO_BLK_UP_TEST_SAVED_CMD`, deletes both and runs the
string as root in `u:r:start_dji_system:s0`. `tgd` plants exactly one fixed command there,
compiled into the binary and never read from a file:

```
/system/bin/setprop ctl.loadrc /vendor/tinkerglass/boot.rc; /system/bin/setprop dji.tinkerglass.boot 1; : upgrade_test
```

`ctl.loadrc` makes init parse `/vendor/tinkerglass/boot.rc` in RAM (synchronously, in the
property-service thread; a runtime-loaded `on property:` action matches later property changes),
and `dji.tinkerglass.boot=1` starts `tinkerglass_boot`. `tgd` is labeled `dji_services_exec`, so init's
existing transition runs it in `u:r:dji_services:s0`. Every failure (missing or mismatched
trigger files, missing rc, mislabeled binary) ends with init doing nothing: the stock UI runs.

`tgd boot` leaves the stock UI alone unless: armed, kill switch off, `bootmode` 0 (a charger boot
is not ours), `/data/dji/amt/state` not an aging mode, firmware build unchanged since the
install, BACK not held, fewer than 2 failed starts, and then the switch to permissive SELinux
succeeds (I8; after a failed one the next boot tries again). Every early exit decides what the
*next* boot finds, because the boot that used the trigger consumed it: retry after a bypass or an early
error; nothing after disarm, the kill switch, a firmware change or the attempt ladder.
If boot cannot take the install lock immediately, it leaves stock running for that boot. It
does not wait past the BACK window or race an uninstall to replant the trigger. Unless the
installer re-arms it, the consumed trigger stays absent until a host restores boot start.

The two files are derived state: `/cache` is wiped by the stock clean-log path, by factory/aging
scripts, by `fs_mgr` on a mount failure and possibly by an OTA. `tgd boot` plants them before it
touches the UI (so a crash during the start retries once), a manual `tgd start` repairs a wiped
`/cache` while armed, and `tg boot off`, `tg uninstall` and a commit without a `boot_rc` all remove
them. The kill switch keeps an armed trigger: the next boot still runs it and starts `tgd boot`,
which exits before touching the UI and plants nothing (the stock reader already consumed the
files), so the boot after that is plain stock. That lets the first boot on new hardware prove the
handoff without taking over the stock UI.

`tg boot never` is that kill switch (`tgd safe on`, after stopping a running session); `tg boot
on` and `tg boot off` end it, in an order where no step in between
allows more than the end state: `off` disarms (removing the trigger) before the kill switch goes;
`on` lifts it only right before arming (tgd refuses to arm while it is on) and puts it back if
arming fails. tgd itself is unchanged: `arm`, `disarm` and `safe on|off` are its commands.

The same tag carries DJI's own saved command (upgrade_test's resume after a reboot). When the
stock reader would run a command that is not ours on the next boot (the tag names a size, the
block holds that many bytes with the marker, and it is not our payload), `tgd` neither overwrites
nor removes it: `tgd arm` refuses ("power-cycle once"), a session start skips the plant and logs
it, and that boot belongs to DJI. A missing or damaged pair runs nothing and is simply replaced.

Known gaps: an interrupted charger boot can lose the trigger. Switched off on USB, the unit
boots into charger mode, where the stock reader consumes the trigger at ~5 s and `tgd boot`
plants it again milliseconds later; powering on within that window leaves the next boots stock
until a host session (`tg arm`, `tg start`) plants it again. Safe, but boot start silently
stops. Also: the unit once panicked (`hung_task`, the only panic in more than a hundred recorded
boots) about two minutes after an install had restarted the UI twice within two seconds: DJI
daemons hung in `optee_open_session` from 10 s after a stock `dji_glasses` was SIGKILLed 1.5 s
into its start. Not reproduced, cause not proven. A panic that late in a boot does not pause
boot start (see Health). `tgd` never stops a `dji_glasses` (stock or ours) that started less than
15 s ago (`ui_settle_s`): it waits, except on an orderly power-off. In-process mods need the
restart: `LD_PRELOAD` is read only at exec, and the trigger runs ~11 s after the stock UI started. If `tgd` itself dies after stopping
the stock UI, nothing restarts the stock UI for that boot (the counter catches it on later
boots when it happens before the health check; later, it is a failure none of our code is left to
notice, see Health); stop sessions with `tgd stop`, never `setprop ctl.stop tinkerglass` (init kills the whole
process group and the UI stays down until a restart). An rc failure can't loop the unit: the
services are not `critical`, syntax errors are skipped, a missing or mislabeled `tgd` is simply
not started. The one write that could stop a boot is damage to `/vendor` during an rw window
(first-stage init loads the SELinux policy from `/vendor/etc/selinux`), which is why rw windows
stay short and verified.

## Validated vs. not yet validated

Hardware results are on fw 01.00.1600. `contract/firmware.json` also lists 01.00.0900 and
01.00.1500 as untested: the ADB and SELinux values (one set for every firmware) are reported
working there; nothing of tinkerglass is validated on them and boot start is off.

| Item | Status |
|---|---|
| tgd install transaction, boot decisions, supervisor, fallback, RAM installs, directory tree | host tests (`device/runtime/tgd/test`, `host/core/test`) |
| TS planner ↔ C index parser | host test |
| Schema 3 platform / firmware compatibility gate | host-tested, including rejection before device operations; uses the build's fixed platform target, not device detection; **not yet validated** on hardware |
| ADB enable over DUML (`tg adb`) | **validated on hardware** |
| SELinux mode detection and the host's permissive switch (busybox `devmem`) | **validated on hardware** (while enforcing, reading the mode is denied: that denial is what "enforcing" looks like) |
| `tgd boot`'s permissive switch (I8) | **validated on hardware** (a normal boot switches before the modded UI; a charger boot and a BACK-bypassed boot write nothing and stay enforcing); host-tested against a fake `/dev/mem` |
| RAM install: tgd mounts the tmpfs, labels on tmpfs files, empty mount point created once | **validated on hardware** |
| Development-site update tried over an existing install | host-tested for RAM target, boot state and no `/vendor` remount; restored install after reboot and web UI **not yet validated** on hardware |
| Sessions: health, stop, restart, crash fallback | **validated on hardware** |
| Real install on `/vendor`: atomic swap, labels, `/vendor` read-only afterwards, natartos removed, `/vendor` otherwise byte-identical to stock | **validated on hardware** |
| In-place switch with a running executable on `/vendor` | **Validated on hardware for the earlier lease-probe build**: the old executable stayed linked at its published path and `/vendor` remounted read-only. |
| Same-content reinstall of the running version | **validated on hardware** (2026-12-07, stack build v0.3.0-c02ab090): healthy at 40 s, `/vendor` read-only, boot start armed. That build withdrew old versions to `.retired-*` instead of deleting them; immediate deletion of idle versions and of such leftovers is **not yet validated** on hardware |
| First install of this design over a version installed by the earlier `tgd` | **validated on hardware** for the build that withdrew versions (2026-12-07): the previous version was renamed to a `.retired-*` entry and `/vendor` remounted read-only. Immediate deletion **not yet validated** |
| `/vendor` remounts during an install, and `tg` commands run in parallel with it | **validated on hardware** (2026-12-07): only two `EXT4-fs (mmcblk0p15): re-mounted` kernel lines (the finalize after the install), no umount; two parallel `tg status --json` and a `tg config` all exited 0 with no lock error. SELinux was permissive for the whole run, so the install lock under enforcing is **not tested**; rollback and revert are **not tested** on hardware |
| Deletion of idle versions and leftovers, a busy executable or mapping-only version kept, low space (refused during a RAM try), a full RAM try, uninstall with a busy version | Host-tested only; the tests simulate free space, the tmpfs and its underlay. **Not yet validated on hardware.** The accepted race (an external exec resolving a path just before the lease probe) is not tested |
| One install receipt (a failed swap leaves current unknown, a commit over an unsettled update keeps its rollback target), receipt-aware low-space cleanup, boot rc preserved on pre-swap failure, identical receipt sync failure, refusal of a broken rollback index, a switch target pinned through concurrent commits | **Host-tested only**, not validated on hardware. The reinstall results above predate these changes. |
| Upload isolation and first-install cleanup, incompatible bundles refused before install, identical retries preserving rollback, health bound to the loaded directory, stale `settle`/`revert`, boot-setting and read-only failures | Host-tested only, including both host/bundle pairings against the previous protocol. **Not yet validated on hardware.** |
| Session admission racing uninstall; boot skips a contended install lock without waiting for a late BACK window | Host-tested only. Shared locking from the boot domain, the skip and the subsequent trigger state are **not yet validated on hardware**. |
| Mods and host sessions in `dji_services` | **validated on hardware**, under enforcing (before sessions became permissive) |
| Boot start: `ctl.loadrc` of the runtime rc, its `on property:` action, `tgd boot` in `dji_services` | **validated on hardware** (kill-switch boot; a boot that takes over the UI, 2026-12-06) |
| `tg boot on\|off\|never` (the order of arm, disarm and the kill switch) | host-tested (`host/core/test/install.test.ts`, against the host `tgd`); **not yet validated** on hardware |
| Labels persisting across a reboot, nothing starting by itself | the old tree in `/data/vendor` did **not** keep them on one unit (01.00.1600: relabeled to `vendor_data_file` at every boot, boot start fell back to the stock UI) but did on another 01.00.1600 unit (cause unknown); `/data/tinkerglass` keeps them: **validated on hardware** (01.00.1600, 2026-12-08: a 0.3.0 tree moved by the commit, then a power-cycle started the platform by itself) |
| `tg reboot` / `tg shutdown` from a host session (hub, link and apps stop first; `sys.powerctl reboot`, or SysMode level 6 as the power button) | **validated on hardware** (2026-12-01): back on USB ~20 s after a reboot; switched off like the stock power-off (charger mode on USB), on again with a normal press. A kernel power-off (`sys.powerctl shutdown`) is not used: the power MCU then ignored the button until a 30 s press |
| Reboot / power-off over the control link, the web app's only way (core.link's `power` writes the same `run/power.req` as `tgd power`) | host-tested (`device/core/link/test`); **not yet validated** on hardware |
| Bypass key at boot | **validated on hardware** (BACK taps at power-on: stock menu for that boot; tested by hand, recorded 2026-12-01) |
| ADB enable while the UI is stopped or crash-looping | **not yet tested** (expected to work: the handler runs in `dji_network`) |
| core.display detour, GUI-hide lease, `EVIOCGRAB` block | **validated on hardware** |
| Background suppression while a shown GUI lies over an app's picture (layer opacity only; visibility and key focus untouched) | **validated on hardware**: background gone, OSD shown during the stream, menu and BACK work afterwards; unit host-tested (`device/core/display/test/bgsupp.test.ts`) |
| Key filter in core.display | host-tested (`device/core/display/test`); **not yet validated** on hardware |
| core.menu: entries from manifests, apps started with fork/exec | **validated on hardware** |
| UI toolkit and settings app (self-drawn frames on the video plane, buttons, screenshots, save, reload) | **validated on hardware** |
| Popup mode (the settings card drawn by the UI itself through core.display, live GUI around it, BACK closes it; each frame copies and redraws only what changed) | **validated on hardware** under enforcing; the frame protocol (`tg_popup.h`: changed area, seqlock) host-tested (`device/core/display/test`) |
| Settings applied through `run/reload.req` from the web app | host-tested; **not yet validated** on hardware |
| Launch requests (`device/sdk/tg_request.h`: one file each, claimed by rename) from the console, tgd, core.link and `tg dev open`; apps the console starts after a change that needs a reload (`run/launch.after-*`, handed to the new UI once it runs) | host-tested (`device/core/menu/test`, `device/core/settings/test`, `device/core/link/test`, `device/runtime/tgd/test`); **validated on hardware** for `tg dev open pcdisplay` and the console's Apps toggles (Screen Cast, Network), in a permissive session (2026-12-07); **not yet validated** from core.link, for apps started after a reload, or under enforcing (SELinux: core.menu renames files in `run/menu/` it did not create) |
| Tinkerglass console (core.settings opened with `tg dev open core.settings`): Home with status pills and LIVE footer, Apps, Settings, a mod's setting toggled live and confirmed by `tg config` | **validated on hardware** (2026-12-07, permissive session); the setting changed back afterwards. A reload-requiring change, Logs and the physical-key route More > Tinkerglass **not yet validated** |
| PC Display from the console's start: `tg dev open pcdisplay` starts the bridge, core.display hides the GUI plane, BACK ends it (bridge log "Back clicked", GUI plane restored, Home again) | **validated on hardware** (2026-12-07, permissive session); no PC connected, so the status pill's Ready, Serving and back to Ready is **not yet validated** |
| Loader health reports: written at the first frame and at 10/20/30 s only, nothing in between (flash wear) | **validated on hardware** (2026-12-07): polling `run/health` every second for 60 s after a start showed changes at the first frame (about 7 s) and at 10, 20 and 30 s, and none in a later 40 s window |
| PC Display: bridge, hardware decode, display output, BACK exit, also under enforcing | **validated on hardware** with eyepiece-pc 0.3 |
| Background mod: uploaded picture | **validated on hardware** |
| Background presets (shipped JPEGs served by the mod), live refresh | host-tested (`mods/background/test`); **not yet validated** on hardware |
| OSD fonts (`osd_fonts`): own atlases for the Betaflight/INAV overlay (`font`, `icons`) | **validated on hardware** with an aircraft sending a Betaflight OSD: text and symbol layers composed on the goggles, the live switch between them and back to DJI's; the INAV canvas **not yet validated**; composition and damaged packs host-tested (`mods/osd_fonts/test`) |
| OSD fonts (`osd_fonts`): glyphs of the goggles' four OSD text faces from an atlas (`goggles_font`) | bundled atlases **validated on hardware** as a separate library (DJI's spacing kept, icons and other fonts untouched, `dji` serves nothing); atlas checks host-tested (`mods/osd_fonts/test`); upload from the app and both parts active in one UI **not yet validated** on hardware |
| Sounds mod (sets, live setting with preview, volume slider) | **validated on hardware**; loudness per volume step not yet judged by ear |
| Analog (`analog`): loading the radio on the goggles, picture (NTSC, colour), search, channel change, leaving to O4 and back, recording, the Album, the no-signal message | **validated on hardware** on the bench (2026-12-08, one transmitter on R6): an O4 Pro air unit linked after analog. Since then the files moved to the data tree: there only the start and the picture are validated |
| Analog: the best of the four antennas, the slow DC correction | **validated on hardware** on the bench (2026-12-08): 120 starts and channel changes, 24 changes of gain and 60 s of picture without a lost sample, 1043 changes of antenna; after the changes for a running O4 aircraft again 60 starts, 24 changes of gain and 60 s; host-tested (`mods/analog/test/antenna.test.ts`) |
| Analog: in flight | one short flight close to the pilot (2026-12-08, one battery): good picture |
| Analog: from O4 to analog while the O4 aircraft stays on | **validated on hardware** (2026-12-08): 12 of 12 radio starts did not link with the aircraft; 5 of 5 switches from a running O4 picture needed one radio start, about 5 s; also by hand from the menu |
| Analog: no screensaver; the UI starting with analog on and no O4 aircraft; the radio staying off O4's channels while the picture is paused | **validated on hardware** (2026-12-08, over USB): a forced screensaver closed 3 of 3 times, 5 of 5 starts, 6 of 6 pauses; 24 analog sessions in a row; 3 of 3 session stops left the stock radio and its service running. With an O4 Pro on, switching there and back and the channel list by hand. Not repeated without the cable |
| Analog: refusing to leave O4 while its aircraft is armed | **validated on hardware** (2026-12-08, O4 Pro armed on the ground): ANALOG refused while armed, accepted once disarmed; the service's own refusal with a simulated aircraft. Not yet tested in flight, or with another aircraft |
| Analog: lines written just before the panel draws them, the panel set to the camera's rate | **validated on hardware** on the bench (2026-12-08, one NTSC camera): about 27 ms from camera to eye (43 flashes), before about 42 (2 flashes); 12 of 12 starts from a recording set once; live more than 100 s without another setting; to O4 and back by hand. A cold start of the camera and a flight: **not yet tested** |
| Analog: the Album with the panel set to the camera's rate | the panel stood still after a video, and the goggles restarted in the end (2 of 2, found 2026-12-08). Since the panel is given back in a mode of DJI's: 4 of 4 videos, the media service kept running |
| Analog: the gain by what a change would save, the antenna changed before a fade, shorter waits in the radio's program | **validated on hardware** on the bench (2026-12-08, one transmitter, carried through rooms and waved about): 7 changes of gain in 148 s, 30 min without a restart of the radio; host-tested (`mods/analog/test/gain.test.ts`, `antenna.test.ts`). A flight: **not yet tested** |
| Analog: PAL, with the panel at 50 Hz | on the goggles with a synthetic signal only (2026-12-08): 8 of 8 starts, 11 of 11 switches between PAL and NTSC while it is shown. With a PAL camera: **not yet tested** |
| Analog: NTSC colour with a weak burst | **validated on hardware** with one bench transmitter on R2. The decoder accepted the burst on 99.99% of lines in a three-second capture. |
| Analog: PAL colour with a weak burst, PAL line comb | synthetic signals only (2026-12-08): decoding takes 12 of the 20 ms of a field on the goggles. With a PAL camera: **not yet tested** |
| Analog: the click filter (single-sample spikes of the demodulated video) | Host and Arm reference comparisons pass. On the goggles, the fused decoder reproduced the previous filter's pixels on a saved NTSC capture and used less CPU. Its effect on a live weak picture has not been checked with matched fields. |
| Analog: 20 MHz reception (setting `bandwidth`, default 10 MHz) | **validated on hardware** on the bench (2026-12-08, R2): 411 s of one picture without a break at a strong link; at -70 dB 20 MHz with the pair average had less grain than 10 MHz in 4 of 4 interleaved windows; 10 of 10 starts from digital without a retry (measured with a hook variant that differs only in how it recovers a held stall). A gain change at 20 MHz still froze the stream for about 0.5 s in 5 of 41 forced changes, so 10 MHz stays the default. The four-antenna variant (MacieGx #4) did not freeze in 16 changes but left the picture noisy after about half of them; that variant is now the code (its two commits on `users/dgalants/stack-analog`), and its noisy picture after a gain change is still open. In flight: **not yet tested** |
| Analog: the settings `bandwidth`, `click_filter`, `temporal_filter` | host-tested (`mods/analog/test/settings.test.ts`: the file is read with defaults, and each filter switch turns its filter off). The console rows, the live switch and the restart for another bandwidth: **not yet tested** on the goggles |
| Analog: `antennas=2 combined` | First indoor hardware run (10 MHz): eight mixed frames, then ordinary selection for the rest of the stream. The first ten seconds had 0.04% ring loss; that build did not record the reason for fallback. The faster packer, per-ms coefficient reuse and new diagnostics are host-tested, **not yet validated on hardware**. Test stationary, not while relying on these goggles to fly. |
| Analog: at range, next to other transmitters | **not yet tested** |
| Analog: full-rate fields recorder | Earlier recorder build, bench, one NTSC camera, permissive SELinux (2026-12-08): 16,387 fields in 274 s, zero drops reported by the ring, 13.78 MB/s. A 10.6 s slice exported at 60000/1001 fps with 637 distinct pictures in 637 frames. This PR's Record handoff, card checks, naming and export changes are host-tested only, and so is finding DJI's clip in the folder DJI fills after `100MEDIA` (`101MEDIA` and on; `mods/analog/test/fieldrec.test.ts`, `rollover`). Enforcing SELinux, PAL capture, CPU cost, a full card, removal and power loss have not been tested on goggles. |
| Analog: H.264 takes converted after the take (`analog_view convert`), the film pill, own takes in `TINKERGLASS/ANALOG`, FAT32 parts | host-tested (`mods/analog/test/convert.test.ts`, `fieldrec.test.ts`, `entry.test.ts`, `device/core/display/test/badge.test.ts`). **validated on hardware** (2026-12-09, NTSC, exFAT): raw takes, two conversions with live view and a cast unaffected (0.43x and 0.60x real time), one MP4 checked frame for frame in count and duration, DJI's counter unchanged. **Not yet validated on hardware**: DJI's DVR or a new take during a conversion, kills, power loss, PAL, SELinux enforcing, the film pill on screen, FAT32 parts |
| Analog: service (crashes, hangs, a stop at any moment, a killed service), channel list, Select Aircraft row, decoder's masking of bursts | host-tested (`mods/analog/test`) |
| Screenshots (`tg dev snap`) and buttons (`tg dev key`) | **validated on hardware** |
| Video-interface lock shared by PC Display and Screen Cast; a Screen Cast bridge signals the holder only when it is a live Screen Cast bridge (pid, start time and binary checked through a pidfd, then signalled through it; without a pidfd nothing is sent and the bridge says "close it first", the log naming the pidfd error) | host-tested (`device/lib/usbvideo/test`); **not yet validated** on hardware |
| The same lock, permissive (#59), RAM push of `feat/screencast-usb` a5e4fc0 (O3 Air Unit linked) | **validated on hardware**: with the first `tg screencast` killed (`kill -9`, its bridge left running), a second one replaced that bridge (the bridge log names it by pid and start time) and cast 44.7 fps liveview; a PC Display menu launch during a cast waited with the goggles' UI shown (`tg dev snap`), took the interface only when the cast ended, and Back ended it. That build could fall back to `kill()` without a pidfd; the pidfd-only takeover (kernel 5.4.123 has pidfds) is host-tested only and needs a hardware re-check |
| Screen Cast over USB on the stack build v0.3.0-c02ab090 (permissive, #59; USB liveview, no drone linked): a 12 s `tg screencast --source=liveview` | **validated on hardware** (2026-12-07): 44.7 fps, 1920x1080 H.264, 492 frames decoded by `ffprobe` |
| The same build: `tg screencast` killed with `kill -9` (its bridge left running), then a second `tg screencast` | **validated on hardware** (2026-12-07): the second cast replaced the first bridge (a new bridge pid, the old one gone) and cast 44.6 fps, 484 frames decoded. The replacement came from the launch (core.menu replaces a running instance of the same entry), so the bridge's own pidfd takeover (`take_interface`) did not run and its log lines were not seen: that path stays **not yet validated** on hardware. A second `tg screencast` while the first was alive was refused by the host ("video interface is in use by another program") |
| The same build: stop from the menu during a cast | **validated on hardware** (2026-12-07): Apps showed Screen Cast on with LIVE "Casting"; the bridge logged `session ended: stopped`, the CLI printed "the goggles ended the cast: the bridge was stopped", the toggle went off and no bridge process remained. The CLI's exit code was not captured |
| Screen Cast, liveview source (`--source=liveview`): the bridge subscribes to DJI's media data channel `zv900_app_liveview_chn` through DJI's client libraries (dlopen from `/system/lib64`, read only) and forwards the H.264 access units | **validated on hardware** (RAM push, SELinux enforcing, no denials from the bridge): a 20 s run gave 947 frames at 44.7 fps and 3.3 to 3.8 Mbit/s, `ffprobe` reads High profile, level 5.2, 1920x1080, a decoded frame matches `tg dev snap`; the bridge uses about 13 MB and no measurable CPU. The browser panel's WebCodecs player was run in Chrome on Linux against an installed build and showed the live stream; with a drone (O3 Air Unit) linked it showed live video at 49.9 fps and 20.0 Mbit/s. The structure layouts of DJI's client calls were found on this firmware (01.00.1600) only; other firmware may change them. **Not validated**: a long run, and the second PC-side consumer of the same channel while DJI's own phone-app share is on |
| Screen Cast, drone source (`--source=drone`): the bridge subscribes to the media data channel `zv900_liveview_pigeon_chn` (the camera picture before the OSD is drawn) through DJI's client libraries and forwards the decoded NV12 frames raw | **validated on hardware** (RAM push, SELinux enforcing, no bridge denials, O3 Air Unit linked): 1440x1080 NV12 frames (stride 1536), a decoded frame shows the camera picture with no OSD or menus (O3 Air Unit, and an O4 Air Unit); the source delivers about 50 fps; USB 2.0 (480M) carried 1440x1080 at 9 to 10 fps (168 to 187 Mbit/s, about 150 ms callback to write) and 720x540 at 27 to 29 fps (125 Mbit/s, about 30 ms). CPU use of the bridge was not measured. `liveview_wlvdec_chn` gave no frame with the drone linked. **Not validated**: the browser panel's NV12 view; the second channel's behaviour with the drone off; no hardware encoder path was tried, so raw frames are all it carries |
| Changes to Screen Cast and PC Display made after the runs above (review fixes): the takeover's SIGKILL reaches only the holder that got SIGTERM; a later HELO for the same stream gets its own INFO, one for another stream sees its INFO and the reason, and an earlier session's QUIT read with a later HELO is ignored; the drone source's first frame is reserved for INFO; no record follows one sent in part; the web app refuses a second video pipe in one page; a cast whose bridge goes silent or whose USB write fails ends as failed; `tg screencast` picks the goggles (or `--serial`) and exits non-zero on a USB failure mid-cast or an output not written out; the lock never names a dead holder, a holder that cannot write its name lets go, and the takeover waits up to a second for a holder still naming itself; a bridge without its ready marker gives the interface back; the NV12 rate is an average with at most one frame of burst (N+1 frames in any N periods); a stop during the drone source's first-frame wait skips the fallback channel; STAT's interval ends when the counters were read; the web panel gives up a pending start when it goes away | host-tested (`device/lib/usbvideo/test`, `mods/screencast/test`, `host/core/test/link-video.test.ts`, `host/cli/test/screencast-sink.test.ts`); **not yet validated** on hardware. Not host-tested (no harness): a drone fallback channel starts with an empty queue and drops an earlier subscription's frames; PC Display resets a stale 3D timing before any thread, keeps the GUI until it has the video interface (a `-1` bridge that cannot open it exits) and bounds its stop's last writes |
| Network mod (`mods/network`), hotspot (`mode=ap`): hostapd as `wifi`, dnsmasq, the holder process, the state file | **validated on hardware** (RAM push, SELinux enforcing, no denials from the session): `tg network` saved and read back the settings and refused a short password, channel 14, an unknown mode, a quote in the name and an unknown flag before the goggles were contacted; `tg config network` hid the password. More → Network brought the hotspot up (WPA2, channel 11, 802.11n); a phone joined it, got 192.168.4.53 from dnsmasq with no default route and pinged 192.168.4.1. More → Network again took it down: no hostapd, dnsmasq or holder left, no state file, `wlan0` down |
| Network mod, join (`mode=join`): wpa_supplicant as `wifi`, busybox udhcpc with the program itself as its script | **validated on hardware** on a WPA2 home network: More → Network had an address by DHCP in about 8 s, no default route added, ping both ways; `network status --json` up; `network up ap` while joined refused (exit 1), a plain `network up` changed nothing (`changed=0`); `network down` left no wpa_supplicant, udhcpc or holder and `wlan0` down; a second `down` said already down; `up` with the mode off exited 3 and touched nothing. Earlier runs of the same `wifi*.c` code: a wrong password ended the bring-up after 20 s with nothing left running; the menu entry chosen again during bring-up and SIGTERM during association and during DHCP left no daemon and `wlan0` down; `dji_network` kept its pid and start time |
| Network mod: refusing while DJI's own Wi-Fi runs (a hostapd or wpa_supplicant not ours); the CLI contract (`up`, `down`, `down --holder`, `status`, `toggle`, holder, state file, zombie holders, a dead holder's interface); daemons recorded through failed starts; the DHCP lease renewal | host-tested (`mods/network/test/network.test.ts`); DJI's Wi-Fi was not turned on during the hardware runs. The network panel was checked only by `svelte-check`; in a browser against real goggles it is **not yet tested**. The `usb-ethernet` link is not implemented |
| Network mod, changes after the hardware runs above | **validated on hardware** for the hotspot (permissive (#59), RAM push of a `feat/network-band` build that contains this branch, goggles' own Wi-Fi off): hostapd and dnsmasq came up with their sockets in `sockets/` in the run directory, and `network signal` no longer touched DJI's `/data/misc/wifi/sockets` (its mtime unchanged); `down --holder` with a wrong start time left the link up, with the right one took it down with nothing left. **Not yet tested on hardware**: a join, the DHCP lease renewal (`udhcpc -r` at half the lease, the link dropped when it runs out), bring-up commands stopping on SIGTERM |
| Network mod, limits seen on hardware | Under SELinux enforcing (before #59), `network status` run from the ADB shell (`su`) read the state as down because it could not see the holder. Hotspot (`mode=ap`) was also joined from a Pixel 6 Pro (WPA2, channel 11), which got an address and pinged the goggles |
| Network mod on a #59 build (RAM push of `feat/network-band`, v0.3.0-ff06e2a4, SELinux permissive (#59)), run as the program from the ADB shell (`su`) | **validated on hardware**: hotspot on 2.4 GHz channel 6 up in 0.8 s (driver loading included); a Pixel 6 Pro joined it (WPA2, 2437 MHz), got 192.168.4.79 and pinged 192.168.4.1. `status --json` from the ADB shell read the link as up. Join on a WPA2 home network: an address by DHCP in 3 to 6 s, no default route. `network down` left no hostapd, wpa_supplicant, dnsmasq, udhcpc or holder, no state file, and `wlan0` down. SIGTERM to `up` 1 s and 3 s into a join ended it ("stopped while the link came up") with the same nothing left. Not run: SIGTERM during a hotspot bring-up (it finishes in under a second) |
| Network band, 5 GHz hotspot, country and `network signal` (RAM push of `feat/network-band`, v0.3.0-ff06e2a4, SELinux permissive (#59)) | **validated on hardware**: join on a home network with `band=auto` (5240 MHz), `5low` (5240 MHz; `freq_list` and `scan_freq` 5180 to 5240, `bgscan=""`) and `24` (2422 MHz, `band_warning` for the O3 uplink band). `network signal` while joined: -21 to -33 dBm, link speed 200 to 433 Mbit/s. A network seen only on channel 157 with `band=5low` was refused in 26 s: "\"…\" is only on channel 157 (5785 MHz), which band=5low does not allow …", nothing left running. A first try before a fix, on a weaker network seen only on channel 6, gave the generic "not connected" message and its scan results held only in-band channels; wpa_supplicant answers FAIL-BUSY to a scan request while its last scan runs (seen by hand), so the look-up scan now retries on FAIL-BUSY. The weaker network was not tried again. Hotspot `channel_5g=36`, `country=US`, `band=5low`: `hw_mode=a`, up in 0.3 s, and a Pixel 6 Pro joined it at 5180 MHz (802.11ac) and pinged the goggles. Refused before anything ran: `channel_5g=36` without a country, and `channel_5g=36` with `band=24` (the message names `channel_5g` and `band`). **Limit**: in ap mode `network signal` (with and without `--peer`) gives `rssi_dbm: null`, "no signal reading": hostapd's `all_sta` has no `signal=` on this driver and `/proc/net/wireless` has no AP row. Not tested: roaming out of the band while joined (host-tested only); the panel in a browser |
| Network mod, changes after all hardware runs above (review fixes: a settings restart handed to a new `up` under the state lock, `up` behind a failed `up` fails, a cancelled `down` changes nothing, the holder's handoff never rolls back a link it does not own, pidfiles kept until the daemon is gone, zombies are no radio owner, `state=`/`wpa_state=` matched per line, an unreported frequency fails a banded join, a lease renewal counts only when recorded and is bounded by the lease, prefix checked on renewal, address republished after renewal, one config read per load) | host-tested (`mods/network/test/network.test.ts`); **not yet validated** on hardware |
| Network mod, later review fixes: the board INI linked from an unnamed `O_TMPFILE` (needs kernel and `/data` file system support), the holder's polls straight to wpa_supplicant's control socket from an abstract address, command output through a pipe, `nak` dropping the address, a join dropped after the join allowance without association or (banded) frequency, `down` resetting the interface of a holder it had to kill, a cancelled handoff answered without the state lock | host-tested (`mods/network/test/network.test.ts`); **not yet validated** on hardware |
| Network mod, join, on the stack build v0.3.0-c02ab090 (permissive, #59; this branch at fb450cc plus the Home rows of the stack) | **validated on hardware** (2026-12-07): `tg dev open network` on a saved WPA2 join went from `starting` to `up` with an address by DHCP, and the laptop pinged it twice; the Home pill went grey, green, then grey again after the Apps toggle turned the network off, and `down` left the state `down` with no address. Not checked in that run, so the two rows above keep their status: lease renewal and a NAK, AP loss and reassociation, the `O_TMPFILE` board INI, the abstract-socket polls individually, and `down` after SIGKILL of the holder |
| A Network `up` waiter rejects a replacement of its cancelled attempt; neither WebADB reconnect nor control-link fallback can switch the goggles behind the password panel; a discarded reconnect releases its USB transport; `tg adb --serial` requires the same serial at USB selection and at ADB reconnect | host-tested with a dry-run link and fake USB devices; **not yet validated** on hardware |
| Screen Cast over the network mod's hotspot (`mode=ap`): `network up` from the bridge | **validated on hardware** (RAM push, SELinux enforcing): More → Screen Cast brought the hotspot up through `network up` in 0.36 s (`changed=1`, `network.state` up, bridge listening on TCP 47800 and UDP 47801) and a Linux PC saw it beaconing (channel 6, WPA2). The first run was cut short (the PC under test crashed, cause not established); the second run is the next row. |
| Screen Cast over the network mod, second hardware run (RAM push of the PR branch, SELinux enforcing, no denials from the session; goggles' own Wi-Fi off) | **validated on hardware**: on a joined WPA2 5 GHz network, Screen Cast by `--host` and by `--discover` (1.1 s, address scan): liveview 1920x1080 H.264 at 44.7 fps, 2.5 to 4.7 Mbit/s, 0 dropped, a decoded frame is the DJI idle screen; the menu entry again stopped only the bridge when the link was already up (`changed=0`), and More → Network then took the link down. Screen Cast with the link down brought it up and the second press took it down again. Not tested: streaming over the hotspot (no app on the phone speaks the protocol) |
| Before the split: Screen Cast's own Wi-Fi hotspot, the same code as `mods/network/src/wifi*.c` | **validated on hardware** (RAM push, SELinux enforcing, no denials outside the ADB shell; Linux PC): up in under 0.5 s once the driver is loaded, the PC got 192.168.4.80 and no default route; `tg screencast --discover` (broadcast) and `--host=192.168.4.1` streamed: without a drone 30 fps, 2.4 Mbit/s, 618 and 637 frames in 20 s; with an O3 Air Unit linked the liveview at 50 fps, 20 Mbit/s and the drone source at `--scale=4` (360x270 NV12) at 30 fps, 35 Mbit/s, 0 dropped; the recordings decode with ffmpeg. Stop (the menu entry again) left no hostapd, dnsmasq or bridge and `wlan0` down with no address |
| Before the split: Screen Cast over a joined network (the same code as `mods/network/src/wifi*.c`) | **validated on hardware** on a WPA2 home network (TP-Link Deco, 5 GHz): `--discover` and `--host=` streamed (20 s: 601 and 635 frames, both decode). Discovery: the goggles' sprdwl chip misses broadcasts while asleep (the bridge received no frame at all for over a minute; `iw ... power_save off` changed nothing), so `tg screencast --discover` falls back to asking each address of the PC's /22: found the goggles in about 1.1 s, 3 of 3 times |
| Before the split: stopping Screen Cast during the Wi-Fi bring-up | **validated on hardware**: the menu entry chosen again 0.2 s and 1 s after the start stopped the bridge while Wi-Fi came up; SIGTERM during association and during DHCP ended it in 0.3 and 0.5 s; each time no hostapd, wpa_supplicant, dnsmasq, udhcpc or bridge was left and `wlan0` was down |
| Screen Cast's side of the network mod's CLI contract (`network up`, `network down`, `changed`, the state file) | host-tested (`mods/screencast/test/net_ask.test.ts`, against the network program built for the host) |
| Screen Cast releases only the link it brought up (`down --holder`), permissive (#59), RAM push of a `feat/network-band` build that contains this branch, hotspot | **validated on hardware**: More → Screen Cast brought the hotspot up; after `network down` and a new `network up ap` from the shell, the menu entry again stopped the bridge and left the new link up (the bridge logged that its link was no longer the one it brought up); with the link brought up by the bridge itself, the second press took it down with no hostapd, dnsmasq or bridge left. Streaming over the hotspot was not tried in this run |
| Screen Cast over the network, changes since those hardware runs: live listener changes, changed-address detection, cancellation at link handoff, and reporting a truncated recording as a failure; the end of the Network mod's grant (`network status` holder) ending the session, DONE on an orderly stop, a launch request always USB and only a menu tap (`TG_LAUNCHED_BY=menu`) serving the network or stopping a bridge, the SIGKILL of a USB bridge that ignores its replacement's SIGTERM, the bridge log's shared rotation and per-minute line quota (I7) | Host tests with fake sources, the host network program and loopback sockets; **not yet validated on hardware** on this stack. `TG_LAUNCHED_BY` from `core.menu` (a tap versus a launch request) is not host-tested: `core.menu` runs only inside `dji_glasses`. |
| Network mod 0.3.0: Screen Cast reads `network status` and never starts or stops the link. The switch starts the saved Mode (`ap` or `join`, default `ap`; stored `off` reads as `ap`, band `auto` as `both`). | Host tests with the dry-run radio (`mods/network/test`, Screen Cast's `net_ask.test.ts`); **not yet validated on hardware**. Hardware rows describing Screen Cast bringing the link up predate this change. The first press with default settings starts a hotspot with a public password; the panel warns. |
| 5 GHz hotspot on by default, channel 36; single toggle back to 2.4 GHz; saved country or fixed `US` fallback | **Not yet validated on hardware**: the new default and migration are host-tested. The earlier manual `country=US`, channel 36 hotspot was validated above. Channels 36 to 48 are low-power, indoor-only in some regions. The user is responsible for local rules: set the actual country in the web panel or `tg network --country=CC`, or turn **5 GHz hotspot** off. |
| Home shows why a Network startup failed and does not overwrite a later link with an old error | **Not yet validated on hardware**. Host tests cover a missing join name, DJI Wi-Fi owning the radio, and failure to hand the link to its holder. If the run directory itself cannot be written, there is no Home file; the program still reports the failure on stderr. |
| Network refuses unreadable or oversized settings; losing the saved settings ends a running link instead of opening the default hotspot | Host-tested with a dry-run link. **Not yet validated on hardware.** |
| Screen Cast over the network mod, on the stack build v0.3.0-c02ab090 (permissive, #59; joined WPA2 home network, liveview, no drone linked) | **validated on hardware** (2026-12-07): a tap on Screen Cast in Apps started the bridge in network mode (TCP 47800, discovery UDP 47801); `tg screencast --discover --source=liveview` connected to it in 1.1 s at 44.7 fps, 442 frames decoded at 1920x1080. The UDP broadcast went unanswered on this Wi-Fi and the address scan (1022 addresses) found the goggles, so a broadcast answer is **not yet validated** here (AP broadcast filtering or the bridge's listener: not investigated). The cast must be started on the goggles first: before that `--discover` finds no bridge. The bridge logged the PC connecting and `session ended: the PC quit`, and kept listening until stopped |
| The same build: stop from the menu after a network cast | **validated on hardware** (2026-12-07): the tap on the running entry logged `stopping`, the toggle went off and no bridge process remained; the Apps toggle then took the network down |
| Hub: lifecycle under `tgd`, IMU fan-out, the MCU stop on every exit path (I10) | host-tested with a fake MCU (`device/core/hub/test`); **not yet validated** on hardware |
| Hub socket from the ADB shell (`su`) in a permissive session | **validated on hardware** (under enforcing `su` may not connect) |
| PC Display head tracking through the hub | host-tested (`mods/pcdisplay/test`); **not yet validated** on hardware |
| Web app on hardware (connect, install, remote, PC Display panel) | **not yet tested** |
| `tgd usb switch` in a host session (`ctl.loadrc` of `boot.rc` and the switch from the session's domain; the page reconnecting without a new device choice) | **validated on hardware** from an init service (`tinkerglass_usbswitch`): `ctl.loadrc` of `boot.rc` and the function setup work from the session's domain, the mode binds in about 0.2 s, ADB is back in it. A first try from a detached child of the ADB shell hung the goggles (init's `stop adbd` kills adbd's whole cgroup between `none` and `tinkerglass`: USB unbound, screen dark until a power-cycle, the unsynced boot trigger lost). A session started from the shell dies with adbd as well, so the host switches before it starts one or starts it again afterwards |
| USB mode at boot start (control 0/1, video; ADB without DUML), BACK bypass leaves stock USB, `tg stop`/install keep USB, `tg-usbd` restart | **validated on hardware** under enforcing (fw 01.00.1600, Windows 11 host); Linux and macOS hosts **not yet tested** |
| The permissive switch (`tgd boot` and the host) | covers the kernel's checks only: init's property service keeps enforcing, so the shell can't change the USB mode or other protected properties |
