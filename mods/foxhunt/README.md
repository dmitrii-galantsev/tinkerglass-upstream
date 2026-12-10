# Fox Hunt (`foxhunt`)

Status: **alpha.** The app builds for the goggles (`./tg dev build --only=foxhunt --experimental`) and runs end to end
on the host (simulated sessions, replays, scripted keys, the radio lease against Analog FPV's real service with a
pretended radio). Its first use outdoors (2026-12-10) held the radio, hunted by level and recorded sessions; Learn
antennas failed there and was reworked from those sessions on the host ("What the field says"). The reworked Learn
antennas has not run on the goggles; see also "Not verified on hardware" below.

Find where a transmitter is from the goggles' four receive antennas and the head tracker: tune the radio to a visible
frequency, do not decode, read the four per-antenna power meters, and turn them with the head attitude into a direction, a
distance band and a 360 degree heat map. A full-screen Tinkerglass app (console Apps, "Fox Hunt").

## Running it

On the goggles: open Apps, Fox Hunt, or `./tg dev open foxhunt`. The app needs Analog FPV installed: it asks Analog
FPV's radio service to hold the radio on a channel while it runs (below). Logs: `./tg logs --mod=foxhunt` (the app's own lines are in
`run/foxhunt/foxhunt.log`). Settings are the `config` of `mod.json` (`./tg config foxhunt key=value`); the app re-reads
them while it runs, except `profile`, `log` and `log_raw`, which apply from the next start.

| Key | Hunt | Panel | Learn antennas |
|---|---|---|---|
| Up | mark (flashes "M 7") | row up | |
| Down | re-zero yaw, clear the ring and the peak hold | row down | |
| Left / Right | expert overlay off / on | change the row's value | |
| Left / Right (Learn antennas, before the start) | | | Quick / Full |
| OK | open the panel | run the row | start facing the drone; while turning: end early; on the result: hunt, or try again after a failure |
| Back | leave (the radio goes back) | close | cancel, nothing saved; on the result: close it |
| Back held | leave | leave | leave |

Panel rows: Channel (PICK with the radio kept), Width (10 or 20 MHz, retunes at once), Learn antennas (`None`, or the
saved one: `Quick, Rough`, `Full, Good`), Lag check, Arrow, Minimap, Target, Logging, Close.

## Learn antennas

The drone on the held channel is the beacon. The screen lists the steps, says in one line what to do now and in the
next what follows, and shows the drone's level, a ring of the directions already heard and the share done.

| Step | Screen | What the engine does |
|---|---|---|
| 1 | `Antenna up, 10 m or more`: the drone's antenna upright (a whoop on its side), near eye level or far enough that the head stays level; without a signal `Turn the drone on`, and OK does nothing; `No radio levels` when the radio log itself gives none for 1 s (then: leave Fox Hunt and open it again) | a transmitter is heard when the strongest antenna's 10th percentile over 2 s is 12 dB over `noise_dbm` (-78 dBm): bursts of other radios do not count. Not heard: no start. Heard but under -70 dBm: `Too far: go closer` in the second line, and OK still starts |
| 2 | `Face the drone, press OK` (Left / Right: Quick or Full); `Too steep: step back` while the head points more than 15 degrees off the horizon, and OK does nothing then | where the head points at OK is the drone's direction. A drone 4 m away on the ground is 25 to 38 degrees down: the turn then teaches a tilted cone of the head frame that a level head never uses (the first hunt outdoors, below) |
| 3 | `Turn slowly in place`, `Keep turning: 60%. It ends by itself`; Full then asks for a turn looking down a little and one looking up. While looks are not taken the first line says why and the second `Paused at 60%` | looks every 40 ms into 15 degree cells; none while there is no signal (`Turn the drone on`), while an antenna is within 6 dB of the noise (`Too far: go closer`), above 60 deg/s (`Too fast: slow down`) or, in Quick, with the head more than 25 degrees off the pitch it started at (`Keep your head level`). Within about 3 m by level: `Too close: step back`, a warning. The share counts the cells after the one the turn starts in, so it is 0 until the head has turned. After a quarter turn the antennas' differences must have followed the head (each antenna against the mean of four, per 15 degree sector, 1.5 dB rms over the sectors: a beacon gave 2.5 to 6, noise 0.4 to 0.8); if not there is no beacon, whatever the level: `Turn the drone on`, and the run ends `No signal` |
| end | by itself at 90 % of the cells (Quick: 24 around, about 20 to 40 s; Full: those and 14 of each band above and below, three turns), on OK, or after 90 s (Full 240 s) | the fit and its scores |
| result | `Done: Rough` (a Quick), `Done: Usable` or `Done: Good` (a Full), or two words for why not and what to do: `Turn more`, `Too fast`, `No signal`, `Too far`, `Too close`, `Wrong way`, `Unsteady`, `No radio`. It stays until OK or Back (60 s at most) | a pattern is saved to `data/foxhunt/cal-<profile>.txt` and used at once, unless the saved one is better: a Quick never replaces a better Full, and a draw goes to the Full (`The saved Full is better and stays`) |

Scores (`engine/fh_calfile.h`, `core/fh_cal.h`): the run is split into interleaved halves of 0.5 s; each half's fit
points the other half's levels over the drone's cone, and the median error of that over 8 s windows is `xerr` (shown as
Repeat). Saved needs xerr 30 degrees or less, the two fits within 3 dB (split), a pattern spread of 1.5 dB (discr), the
level facing the drone 1 dB over the level facing away (fb) and the cells (Quick 80 %, Full 60 %). A Quick is Rough
whatever it scores; a Full is Usable at xerr 20 and split 2, Good at xerr 10, split 1.2 and 85 % of the cells. The
scatter of one look around the fit (resid) is shown and stored but gates nothing: outdoors it was 4 to 5 dB on runs
whose halves agreed to 5 to 10 degrees, and on a fan indoors 4 to 5 dB with levels that repeated to 1.5 dB. Limits and what the field runs gave: "What the field says" below.

The pattern is a function of the drone's direction in the head's frame (azimuth and elevation, from the full attitude:
pitch and roll are in it, here and in the estimator). It knows nothing of where the user stands: walking during the run
smears it, and the hunt shows bearings from the user, not a position.

What it does while open (`app/foxhunt.c`): a tail thread reads DJI's `/blackbox/<flight>/sdrs/S2Whole-*.log` read-only
every 20 ms; a hub thread takes the head attitude from `core.hub` (reconnects every second when it is gone); an engine
thread cuts 10 ms blocks and runs the ring, the estimator and Learn antennas; the main thread draws the HUD at the `fps`
setting (60 by default, 30 in the overlay) with `tg_ui_present_rects`, and a map thread draws the minimap; the recorder's
thread writes the session; `app/fh_flow.c`'s thread keeps the radio lease. PICK, TAKE and the note are static: drawn
only when what they show changes. It writes `run/foxhunt/status` for Home: grey `Pick` with the last channel, amber
`Radio` with the seconds of a take, green `5695 · 10` with the level while hunting, and a note's tone and text. On
leaving it lets the radio go, gives the screen back, stops the threads, closes the session (final `meta.txt`) and leaves
a grey `Off` row with the last channel (no `pid=`, so Home keeps it). Without a radio log, a channel or the head tracker
it keeps running and says which is missing. `foxhunt --hunt` skips the radio and hunts on whatever channel the radio is
on (the old way); `--overlay` does that over Analog FPV's picture.

`FH_PROF=1` in the environment logs frame times, draw time per element and the present's parts to `foxhunt.log` and TXT
records every 2 s; `FH_PROF=2` also feeds a moving fix, to measure the arrow and the minimap without a transmitter.

## Driving it

The app reports every screen and the hunt's numbers (`app/fh_report.c`, `tg_ui_report_*`), so `tg ui` and `tg mcp`
drive it without a screenshot (`docs/dev.md`, "Driving the UI"). `tg ui open foxhunt` starts it as a menu tap does.

```sh
./tg ui open foxhunt
./tg ui state                                  # screen "pick", its rows and values, the selection
./tg ui set Width 20                           # the Width row (10 or 20 MHz)
./tg ui go "R2 5695"                           # select that channel row (or select "R2 5695")
./tg ui ok                                     # take it: TAKE, then HUNT
./tg ui expect 'screen=hunt field:channel=5695 field:bw=20 field:radio=holding'
./tg ui expect 'field:level_db<-40 field:conf>=0'
./tg ui press OK                               # the panel
./tg ui expect 'screen=panel row:Width=20'
./tg ui back                                   # the hunt again
./tg ui close                                  # leave: the radio goes back
```

Screens: `pick`, `take`, `note`, `hunt`, `panel`, `cal`, `phase` (the Phase log, below). Rows are named as drawn (`Last`, `Search`, `R2 5695`, `Type`,
`Width`; the panel's `Channel` through `Close`). The hunt has no rows: its fields are `state`, `channel`, `bw`,
`level_db`, `ant` (the four antennas), `conf`, `az`, `el`, `range`, `dist_m`, `cal` (`None`, `Quick, Rough`, ...), `radio`
(the lease's state), `fps` and `marks`. Learn antennas (`cal`) has the rows `Mode`, `Now` (the line that says what to do),
`Progress`, `Verdict` and after the run `Next` and the scores, and the fields `cal` (`Ready`, `Turning`, `Rough`, `Usable`,
`Good`, `Failed`), `cal_mode`, `cal_step`, `cal_progress`, `cal_hint`, `cal_why`, `cal_kept` and `level_db`. Predicates compare numbers (`field:level_db<-40`, `field:el>=-90`).

A script starts a hunt from cold (stop at the first failure, each step timed):

```sh
cat > hunt.txt <<'EOF'
# tg ui run hunt.txt
open foxhunt
expect screen=pick
set Width 20
go "R2 5695"
ok
wait screen=hunt field:channel=5695 field:radio=holding --timeout=20000
expect field:fps=60
EOF
./tg ui run hunt.txt
```

`tg mcp` serves the same calls as tools: `ui_open {"app":"foxhunt"}`, `ui_state`, `ui_set {"row":"Width","value":"20"}`,
`ui_go {"path":"R2 5695"}`, `ui_press {"keys":["OK"]}`, `ui_wait {"predicate":"screen=hunt field:channel=5695"}`,
`ui_run {"script":"..."}` and `ui_close`. The radio side needs Analog FPV installed, as on the goggles; on the host the
tests drive it against Analog FPV's real service with a pretended radio (`test/fh_analog_stub.c`).

## The flow

| Screen | Shows | Keys |
|---|---|---|
| PICK | Last (clock, `5695 · 10`, when remembered), Search (radar; `4 s` while running; `Search off` while the radio is held or Analog FPV shows a picture), Found with the age of the search, the found channels by level (`R2 5695`, a bar, `-48`, a picture icon where the search saw video), Type, Width | Up/Down row, OK take or search, Left/Right width, Back leave (or back to the hunt when opened from it) |
| Type, editing | `5695`, the digit under change in cyan | Left/Right digit, Up/Down value (5470 to 5969), OK take, Back cancel |
| TAKE | radio icon, `Radio`, seconds, `5695 · 10` | Back: let go, PICK (over a picture: leave) |
| HUNT | the HUD; the channel chip says `R2 5695 · 10` from `analog.status`, `No channel` when the radio log's channel differs | as in the table above |
| note | `Radio busy` (another mod holds the radio) | OK or Back leaves |

- Opening with the radio O4's (or Analog FPV's search) shows PICK and touches nothing until OK. Opening while Analog FPV
  shows its picture takes the radio on the picture's channel at once, with the configured width. Opening while another
  mod holds the radio shows the note.
- TAKE waits for `state=holding` for Fox Hunt on the asked channel and width, then shows the hunt. A status older than the
  request does not count; `failed`, `digital` or `foxhunt_take_s` (45 s) without the hold: PICK with `Radio failed` (or
  `O4 armed`).
- HUNT: losing the hold (another `set-mode`, the service killed or failed) lets the lease go and shows PICK with `Radio
  lost` or `Radio failed`. A `starting` while the lease is held is a retune (the panel's Width, a new pick).
- Search appends `search all` (only while the radio is not held and no picture is on); the list follows
  `scan-results.txt`. Leaving after our own search that nothing took sends `set-mode digital`, so the radio is not left
  hooked in `searched`.
- Leaving closes the lease and the screen at once; the radio goes back in the background (Analog FPV's Home row shows
  it), to O4 or to the picture the hold replaced.
- Notes, two words, in a chip on PICK: `O4 armed` (amber; the take is refused), `Radio failed`, `Radio lost` (red),
  `Analog off` (Analog FPV missing from the installed index; the take is refused), `Radio busy`.
- The screen: full screen whenever the plane is free. Over Analog FPV's picture the app opens as an overlay and, once
  the hold has stopped the picture, closes it and opens full screen, keeping the HUD (`full screen in N ms` in the log;
  23 ms on the host). If the full screen is refused the overlay stays for that session (logged).
- The channel taken and the width are remembered in Fox Hunt's own config (`freq_mhz`, `width`) for Last.

## Holding the radio

`radio/fh_hold.c` is a thin client of Analog FPV's radio lease ([mods/analog/README.md](../analog/README.md), "The radio
lease"): `fh_hold_take` refuses while an O4 aircraft is armed, takes `hold.lock` and appends `hold freq <MHz> bw <10|20>
holder foxhunt`; `fh_hold_renew` touches the lock once a second; `fh_hold_status` reads `analog.status` (`ours` while it
says `holding` for Fox Hunt); `fh_hold_release` closes the lock, and the radio goes back to O4 or to the analog picture
it replaced. Dying gives it back too: the kernel drops the lock. `app/fh_flow.c` drives it from a thread of its own
(renew and a status read every 200 ms), so a slow frame cannot let the lease go stale. Tested against analog's real
service on the host (`test/fh_hold_test.c`, and the app itself with `test/fh_analog_stub.c`).

## Phase log

A screen of its own (the panel's row `Phase log`, value `Off` or `REC 02:13`) that lends the radio to the 4-chain
covariance logger of `mods/analog/tools/iqcap` (`cov4`, `cov.bin` with the head attitude) and takes it back: design in
`foxhunt-research` `reports/phaselog-ui-design.md`. Only over Analog FPV's picture, with ANALOG on.

| State | Shows | Keys |
|---|---|---|
| Ready | free space, the last log, the head, the four levels (dBm, from the radio log) | `Start`, `Find`, `Map` |
| Blocked | `Needs ANALOG` (no picture), `Needs laptop` (SELinux enforcing), `Card full` (under 300 MB), `No tool` | `Find`, `Map` |
| Starting | steps 1 to 3: the radio given over, the capture hook loading, cov4's gain search | none |
| REC | time, segment, restarts, pauses, flips, lost, card rate, size, gain, marks; levels (dB), the three pair phases and coherences from cov4's live file | `Mark`, `Stop`, `Map` |
| Saving | steps 1 to 3: the file closed, our hook loading back, the radio taken back | none |
| Saved, Failed | the run, or the reason and what to do | `New log` or `Retry`, `Done` |

Back leaves the screen, but not from Starting to Saving; leaving Fox Hunt then (EXIT) leaves the log
running: it ends by itself and the runner loads our hook back. Left/Right and Up/Down move between the buttons.

- Start writes `phase.run` (dir, mhz, bw) in the run dir, pauses the engine and the radio log reader, and starts
  `sh run-cov4.sh <mhz> 600 <dir> --handover 20 -- --no-keys --live <run dir>/phase.live` detached (stdout to
  `start.log`). Once its hold takes Analog FPV's `list.lock` the lease is lent (`fh_flow_lend`); the runner's exit codes
  before it detaches (3 tool, 4 SELinux) and `STATUS` lines become the Failed reasons. Stop sends SIGTERM to cov4 only
  (`/proc/<pid>/comm` is `cov4`); after `restored` the lease is taken again and the hunt goes on.
- Logs go to `<card>/tinkerglass/foxhunt/phase/YYYYMMDD-HHMMSS/` (cov.bin, run.log, STATUS, start.log, marks.txt).
  `marks.txt` is `mark <n> <CLOCK_MONOTONIC us>` per wearer's mark, and `mark <n> <us> map <step> <phase>` per Map phase.
- Opening Fox Hunt while a log runs (`phase.run`, a moving `seq` in the live file, its pid `cov4`) attaches to it.
  So does opening it while that log's runner still holds `list.lock` without cov4 (it is loading a hook, `STATUS` not
  yet `done` or `failed`): Starting before cov4, Saving after it.
- The radio is asked for again only on the runner's `restored`, or once `list.lock` is free without that word (the
  runner died); never after a time alone, since the runner may be in a hook load. A cov4 whose live file stands for
  2 s, or that has not recorded 120 s after the start, gets SIGTERM. While anyone holds `list.lock` the channel
  screen refuses a take with `Radio busy` (Analog FPV's service would start a hold beside the loading tool).
- `foxhunt_phase_max_s` 600, `foxhunt_phase_min_free_mb` 300, `foxhunt_phase_handover_s` 20 (contract limits).
- The capture hook `radio4_hook.bin` is MacieGx's, vendored byte for byte from 6d7fe2ca (`phaselog/radio4/SOURCE`;
  sha256 `b1aadff1…757d868f`, checked by the runner). It stays out of anything published.
- **Find**: Ready or Blocked; 2 s of levels with nothing covered, then the chain that falls 6 dB or more under a hand,
  and by how much. `Again` restarts it, `Done` or Back ends it.
- The map: six places from a public teardown (Fold L, Fold R, Brow L, Brow R and the crossed pair at Nose), empty and
  dashed until `antennas.txt` (radio log chains) or `antennas-phase.txt` (cov4 chains) in the data dir names a chain:
  `spot <label> <x_cm> <y_cm> <chain|-> <known|guess> [sure|likely|none|open]` per line, `_` in a label drawn as a
  space; other lines are ignored. Under it the four chains in a row with their levels.

### Map antennas

A guided run that finds which chain is which place (`app/fh_antmap.c`, no drawing; thresholds `FH_AMAP_*` in
`fh_antmap.h`, first values, none measured). Steps: Still, cover Fold L, Fold R, Brow L, Brow R, Nose, Fold down,
Unfold, Tilt left, Tilt right, and Sweep only in a log (the first tilt triggers on 20 degrees of roll either way, the
second on the other way: the roll's sign is the Axes check's to judge). Each step: base (2 s steady), act (the prompt, 10 s for its
trigger), hold (2 s, the bar), release (back within 3 dB for 1 s), verdict (1 s), then the next by itself. A step that
fails (`Keep still`, `Hands off`, `Only that spot`) starts again once, then stays unclear. `Again`, `Skip`, and `Done`
on the fold steps; Back leaves Map at once, nothing saved. Covers, folding and the tilts give points per chain and
place; a chain goes to its best place when it leads (sure: 4 points and 2 ahead; likely: 2 and 1). The end says
`3 of 4 placed` and the map in words; `Save` writes `antennas.txt` (radio log's levels) or `antennas-phase.txt` (in a
log, cov4's), whole, by rename; `Redo` starts again. Every phase is a line in `foxhunt.log` and the session
(`map <step> <phase> t=<us>`), every verdict its base, hold, release, drops, attitude and points; the whole table goes
to `antmap-HHMMSS.txt` in the session (and the log) at the end.

### Axes check

A guided run (`app/fh_axes.c`, no drawing; thresholds `FH_AXES_*` in `fh_axes.h`) that says whether yaw, pitch and roll
move the way the code assumes (`tg_hub.h`: yaw right, pitch up, roll right ear down) and how much the tracker drifts.
Button `Axes` on Ready and Blocked; it needs no radio. Steps: Still (5 s: yaw within 0.05 deg/s, pitch and roll within
1 degree, 90 samples a second; else `Drift`, `Shaky`, `No tracker`), Tilt right, Tilt left, Look up, Look down (15 to
70 degrees against Still's attitude), Turn right, Turn left (45 to 135), Aim (OK on a fixed mark), Round right, Round
left (OK facing the mark after 300 degrees or more, else `Turn more`). A move the wrong way past Still's attitude is
`reversed`; a move whose other two angles change more than half as much repeats once, then reads `mixed` (the sign
still counts). 15 s without the move: `Again`, `Skip`. From the two rounds, `c` the yaw gained minus 360 and `T` their
times: drift `(c_R/T_R + c_L/T_L)/2`, yaw scale error `(c_R - c_L)/720`; pass within 0.15 deg/s and 2 %. From Aim on
the middle of the screen shows the mark against the head as the hunt's arrow takes it (`fh_hud_rel`, the same
function the arrow uses). The end: `Axes: N of 3`, the drift and scale, `Done` and `Wrong` (the arrow or a figure moved
the wrong way); either writes `axes.txt` in the data dir, whole, by rename; Back writes nothing. Nothing is corrected:
a reversed axis is a code fix. Every step's start, verdict and angles before and after go to `foxhunt.log` and the
session.

tg ui: screen `phase`; rows are the buttons. Fields `plog.state` (`ready`, `blocked`, `starting`, `rec`, `saving`,
`saved`, `failed`), `plog.why`, `plog.step`, `plog.t_s`, `plog.seg`, `plog.restarts`, `plog.pauses`, `plog.flips`,
`plog.lost`, `plog.gain`, `plog.marks`, `plog.dir`, `plog.imu_hz`, `plog.level`, `plog.unit` (`dBm` or `dB`),
`plog.phase`, `plog.coh`, `plog.find`, `plog.drop`, `plog.find_chain`, `plog.yaw`, `plog.pitch`, `plog.roll`; while
Map runs `map.on`, `map.step`, `map.n`, `map.phase`, `map.bar`, `map.src`, `map.base`, `map.drop` (dB under the base
now; the step's drops at its verdict), `map.roll`, `map.verdict`, `map.result`, `map.hit`, `map.place` and `map.conf`
(six words in the places' order), `map.placed`, `map.saved`, `map.steps` (every step's verdict) and `map.last` (the
step decided last, its four drops and verdict). While Axes runs: `axes.on`, `axes.step` (`still`, `tilt_r`,
`tilt_l`, `up`, `down`, `turn_r`, `turn_l`, `aim`, `round_r`, `round_l`, `summary`), `axes.phase`, `axes.bar`,
`axes.yaw`, `axes.pitch`, `axes.roll` (against Still's), `axes.verdict` (`ok`, `rough`, `reversed`, `mixed`, `small`,
`skipped`, `drift`, `shaky`, `none`, `more`), `axes.result`, `axes.rest_drift`, `axes.drift`, `axes.scale`,
`axes.passed`, `axes.saved`, `axes.axes`, `axes.steps`, `axes.mark` (the mark's azimuth and elevation against the head).

Not run on the goggles at all: the runner from the app, the lend and take back, attach, the live file, Find, Map and Axes
(the host tests run the real `run-cov4.sh` with fakes of cov4, the hold and `analog_view`, against Analog FPV's real
service with a pretended radio). The hook loads need SELinux permissive (`Needs laptop`).

## The arrow and the sweep

The first hunt outdoors (2026-12-10, session `20261210-042439-3306`): two Quick runs 4 m from the drone, which lay
flat on the ground with its dipole horizontal, aimed 36 and 38 degrees down; then a walk away, a look round and a
straight walk back. The arrow stood 95 degrees off the nose for the 45 s of the walk back with a sigma of 8 degrees,
and 33 off before. A replay on the host gives the same 2815 EST records, so the load (5 ms of CPU per block) made the
arrow late, not wrong. Facing the drone, each antenna against the mean of four read 0, +10, +3, -12 dB at the spot and
+4, -5, -4, +4 dB on the walk: what the turn learned there does not describe the same direction from further off.

- **The sweep**: the level against the head's yaw over the last 20 s with the walk's trend taken out (level = a + b t +
  c cos(yaw - az)), from half a turn of the head on. The head shadows a transmitter behind by 5 to 9 dB whatever its
  polarisation. On that walk it answered 128 of 142 s and was within 45 degrees of the drone in 118; the old ring
  (no trend) was 32 to 105 off. It is the ring's bearing now (`ring_az_deg`, RING records), and the arrow before a
  calibration. A calibration stores where the sum of the four is strongest in the head frame (20 to 25 degrees left of
  the nose there) and the sweep is turned by it.
- **A Rough calibration's arrow** is shown while a sweep of the last 10 s is within 55 degrees of it (75 to drop it).
  Otherwise the sweep's bearing is shown as an outline for 30 s, and after that `Turn head`. On that walk (the head's
  frame raised 37 degrees so that the runs pass): the arrow is shown 125 of 142 s and is over 60 degrees off in 1.
  EST's `best` carries what was shown in its upper half (0 the calibration's, 16 the sweep's, 32 neither).
- A Full that graded Usable or better is shown as it is: in the simulator its arrow beats the sweep (two of six worlds
  put the sweep 70 and 110 degrees off). No Full has been made on hardware.
- Calibration files are version 3: older ones, all aimed steeply, are not used.

## The radio log runs out

DJI's logger numbers its `S2Whole` files 0 to 99 within one boot (one `flight` directory), ends a file at 100 MiB (5.6
minutes of a listening radio) and at every reload of the radio (a take, a release, a width change, Analog FPV's picture
or search starting), and after file 99 writes nothing until the goggles restart. So a boot has at most 9.3 hours of
levels, less by up to one file per reload. On 2026-12-10 the goggles ran on external power: file 50 was reached 2.9 hours
after the boot, before Fox Hunt first ran (Analog FPV work), 28 Fox Hunt starts took files 50 to 97 in 2.7 hours, and
the log ended 5.9 hours after the boot. A day on batteries restarts the goggles before that (an hour of hunting is 11
files); a long day on external power does not.

- The tail reports it (`fh_tail_full`: the current file is number 99, at 100 MiB, idle for 2 s): the hunt says `Radio
  log full` in red with `Restart goggles`, Home's row and `tg ui` say the same, Learn antennas says it instead of asking
  for the drone, and the session gets a SRC record (event 7) and a TXT line.
- A log that gives nothing for 15 s while the lease holds the radio, whatever its number, is `Radio log stopped`, `Open
  Fox Hunt again` (SRC event 8). A retune takes about 11 s without levels, hence 15.
- The way out of this limit is the radio hook's own level meters ("Plan").

## Sessions

Every run records to `<SD card>/tinkerglass/foxhunt/<YYYYMMDD-HHMMSS-xxxx>/` (without a card:
`data/foxhunt/sessions/`, capped at 512 MB): `fh-NNN.fhl` record chunks, `raw-NNN.bin` (the radio log's bytes as read,
while `log_raw` is on), `meta.txt` (key=value, rewritten every 10 s and at the end). Old sessions are pruned to
`log_cap_gb`; a session holding a file named `keep` is never pruned. The record layouts are in `log/fh_rec.h`, their
meaning in the data review. Two conventions of the app: a KEY record with bit 0x80 set is an engine command (`FH_CMD_*`)
applied at that point of the inputs (`FH_CMD_CAL_START` opens Learn antennas in Quick, `CAL_FULL` in Full, `CAL_AIM` starts
the turn, `CAL_END` ends it early, `CAL_CLOSE` puts the result away; `WIGGLE` is from older builds and does nothing), the
others are tg_ui keys with the UI mode before and after (0 hunt, 1 panel,
2 Learn antennas, 3 Phase log; 16 + the flow's screen for PICK, TAKE and the note: 16 PICK, 17 TAKE, 18 note, 19 hunt, 20 leave); STAT `est_us_d10` is in tenths of a µs, HUD times are in units of 10 µs.

```sh
cc -O2 -o fhlog mods/foxhunt/tools/fhlog.c mods/foxhunt/log/fh_logread.c
./fhlog check <session>; ./fhlog info <session>; ./fhlog csv EST <session> > est.csv
adb pull /mnt/media_rw/sdcard0/tinkerglass/foxhunt/<session> .
```

Replay: `foxhunt --replay <session> [--fps N] [--out DIR]` (host build or on the goggles) feeds the recorded inputs
through the same path as the live app, draws the HUD at N frames per second of session time (30; 0 for none), writes the
replayed session under DIR and prints `replay: N blocks, M mismatches`: the BLK and EST records must match the
recorded ones bit for bit, also between the goggles and a PC: the engine is built with `-ffp-contract=off` and calls
the `fh_m_*` functions of `core/fh_dmath.h`, never libm's exp, log, pow, sin, cos or atan (the goggles' Android 9 libm
rounds them differently from glibc). Sessions recorded by builds before that rule replay exactly only with that build on
the goggles. A session recorded by a build with other calibration rules replays its BLK records exactly and its EST
records up to the first Learn antennas whose outcome differs (the field sessions of 2026-12-10: 0 BLK differ). A session
recorded while the disk was full (log level 3 drops CHAN and KEY) does not replay
exactly. The host build also has `foxhunt --sim <hunt seconds> [seed]`: a simulated session (2 s still, Learn
antennas in Full, then the hunt with a mark every 5 s) written through the recorder.

## Building and testing

`pnpm test` (or `npx tsx --test mods/foxhunt/test/foxhunt.test.ts`, about 30 s) builds and runs every C test in
`test/` and the app end to end (`fh_field_test` runs Learn antennas on the owner's field sessions when
`~/git/ai/foxhunt-research/hw/sessions/field-20261210` or `FH_FIELD_DIR` has them, and is skipped elsewhere): `--sim 20`, `fhlog check`, `--replay` with `TG_UI_CHECK_RECTS=1` and checks on a
dumped frame, a `--hunt` run with scripted keys, and the radio lease against Analog FPV's real service
(`test/fh_analog_stub.c`): search, pick, width, a new pick from the panel and leave; opening over the picture; another
holder and Analog FPV missing; a radio that fails to load. `TG_ASAN=1` builds them under ASan and UBSan. A host build of
the app by hand:

```sh
cc -O2 -ffp-contract=off -std=gnu11 -DTG_HOST -I device/lib/ui -I device/sdk -I device/runtime/common -pthread -o /tmp/foxhunt \
  mods/foxhunt/{app/*.c,radio/*.c,log/*.c,engine/*.c,hud/*.c} device/lib/ui/{ui,draw}.c device/runtime/common/tgc.c -lm
TG_ROOT=/tmp/fhroot TG_UI_FONTS=device/lib/ui/font TG_UI_DUMP=/tmp/f-%03d.ppm /tmp/foxhunt --sim 20
```

Install it persistently with the stack's mods: Fox Hunt and Analog FPV are experimental, so `tg install` from the tree
(which builds without them) fails with `no mod "network" in this bundle`; build first and install that bundle:

```sh
./tg dev build --experimental
./tg install --bundle=out/tinkerglass-0.3.0.zip --mods=background,pcdisplay,sounds,network,screencast,analog,foxhunt
```

## Profiling

`FH_PROF=1` (or `2`, with the moving fix) writes `prof` lines to `run/foxhunt/foxhunt.log` every 2 s: frame p50, p95
and max, the present's parts, and count/mean/max µs per element. For where the cycles go, build with `-g` and without
`llvm-strip` (same flags as `mod.json`), run it from `/data/local/tmp` with `FH_PROF=2`, then on the goggles (root,
the kernel exposes the A55's PMU):

```sh
simpleperf stat -p <pid> --per-thread --duration 10 -e cpu-cycles,instructions,stalled-cycles-frontend,stalled-cycles-backend,raw-l1d-cache,raw-l1d-cache-refill,raw-l2d-cache-refill
simpleperf record -p <pid> -g --duration 10 -o /mnt/media_rw/sdcard0/tinkerglass/<dir>/perf.data   # never on /data
```

Pull `perf.data`, put the unstripped binary at its device path under a `symfs` directory and run the NDK's
`simpleperf/bin/linux/x86_64/simpleperf report -i perf.data --symfs symfs --sort tid,symbol`. Low IPC with many L1 and
L2 refills means a memory-bound loop: change what it reads and writes. A compute-bound loop goes to llvm-mca: wrap it
in `__asm volatile("# LLVM-MCA-BEGIN name")` and `__asm volatile("# LLVM-MCA-END")` behind a macro that is empty
unless `FH_MCA` is defined, compile it to assembly with the NDK's
`aarch64-linux-android29-clang -O2 -ffp-contract=off -mcpu=cortex-a55 -DFH_MCA -S` (and the include paths), and run
`llvm-mca -mtriple=aarch64 -mcpu=cortex-a55 -bottleneck-analysis -timeline` on the `.s`. mca models no cache misses:
confirm every change with `FH_PROF` on the goggles.

Measured 2026-12-09 at 60 fps with `FH_PROF=2`: the main thread runs at IPC 0.46 with 58 % of its cycles stalled in the
back end and 4.4 % of L1 accesses refilling; the map thread at IPC 0.59. Cycle shares: `fh_map_draw` 32 % (map
thread), `conv_rect` 13 %, `fh_arrow_draw` 12 %, `fh_blend_row_a8` 7 %, `stroke` 5 %, `halo_half` 4 %, `memcpy` 4 %,
`memcmp` 3 % (main thread).

## Not verified on hardware

The app has run on the goggles since 2026-12-09: its log of 2026-12-10 shows it reading the radio log, the radio held
about 10 s after the start, the switch from the overlay to full screen in under 0.5 s and sessions recorded to the card.
None of the points below was checked there on purpose; the reworked Learn antennas has not run there at all. Open: whether the app's SELinux domain may read `/blackbox`; the radio log's
write latency in use; whether the channel message repeats (the tail starts at the end of the newest file, so until one
arrives the channel chip says "No channel" while levels still work); frame time and pixel counts on the A55 (HUD
records); the estimator's cost per block (STAT); free space and the pruning on the real card; the tick to IMU offset.
The radio lease from the app: the time from OK to `holding` and back to O4, whether the radio log's channel message
follows a hold (else the chip says "No channel"), the overlay to full screen switch over a picture (a flash of DJI's UI
between the two is expected), and whether Fox Hunt's SELinux domain may write `analog.cmd` and lock `hold.lock`.

## What the field says (2026-12-10, not yet repeated)

First use outdoors: the owner's 25 mW VTX on 5695 MHz, the drone on the ground about 2 to 4 m away (levels -32 to -42 dBm
facing it), three Learn antennas runs of 41 to 55 s, all failed by the first rules. From the sessions, on the host:

| What | Result |
|---|---|
| One look against the fit | 5.0 to 5.2 dB rms, and 3.6 to 4.4 dB on the levels relative to the mean of the four (the simulator: 1.6 to 2.4) |
| The same head direction (within 1 degree) seen again 5 s or more later | 3.4 to 5.2 dB apart per look; within 1 s and 0.3 degrees: 1.1 dB. The scatter is fading that changes with a few centimetres of head position (the owner may also have walked), not noise of the meter and not a pattern too fine for the fit |
| Shifting the levels against the attitude | the residual is flat (within 0.1 dB) from -300 to +50 ms: no lag large enough to matter, and none that this data can measure. Sync wiggle's -1000 ms was its search limit, and its correlation of level with yaw has no fixed sign: removed |
| Old rules | residual 5.1 against a limit of 4, coverage 40 to 56 % against 60 (two of the three bands needed looking up and down, which nothing asked for): failed |
| New rules, the same inputs | run 1: a Quick, Rough, 18 s after OK; run 2: Rough after 40 s; run 3 (the head stood for 15 s, then spun at 80 deg/s): `Turn more` |
| What a Quick's pattern is worth, with the estimator | on later levels of its own run: 15 degrees median error. On another run: 16 degrees (run 1's on run 2), but 105 (run 2's, learned looking 45 degrees down, on run 1) and 86 (on run 3, made about 2 m from the drone). So: Rough, and Full for more |
| Levels with their antennas shuffled every 0.3 s | xerr 80, discr 0.8: failed |

The fan (the same night): the goggles on an oscillating fan, 78 degrees each way in 6.1 s, the drone in another room
through a wall, nobody near, 124 s of sweeps with levels (18 sweeps).

| What | Result |
|---|---|
| The same yaw across the 14 sweeps after the room was empty | 1.2 to 1.6 dB per antenna (0.9 to 1.2 relative to the mean of the four, 0.9 the total): the meter and a still room repeat. Outdoors with the owner turning: 3.4 to 5.2 |
| One look against the fit, on 30 and 60 s stretches | 4.1 to 5.0 dB, as outdoors: each antenna's level swings 14 to 18 dB within the 78 degrees, in features about 10 degrees wide that repeat sweep after sweep. The residual is this fine structure of the place, which harmonics of degree 4 cannot follow; a person turning does not retrace it, so outdoors it looked like noise |
| Lag | rightward and leftward sweeps agree best with the levels paired with the attitude 40 ms later (0.89 dB; 1.49 at 0; within 0.05 dB from 30 to 45 ms), and the front end cut with `align_ms=40` puts the best at 0. The default is now 40. At 60 deg/s that is 2.4 degrees |
| A pattern from one stretch on the levels of another, with the estimator | the bearing stays within 3 degrees of the same direction between stretches of the empty room (60 s stretches: +3 and -2), 9 to 10 from the first stretch, when the room was not yet empty. Hold-out xerr 0 to 5 (15 on the first stretch), split 0.3 to 0.75, discr 2.8 to 4.2 |
| Learn antennas on a stretch | `Turn more`: 78 degrees is 25 % of a Quick's cells |
| The radio log | DJI's `S2Whole-0367-99.log` stopped growing at 104,866,590 bytes 17.5 minutes into the session and nothing followed (a listing 40 minutes later: no file after 99, other logs still growing, 26 files kept). See "The radio log runs out" |

The fan in line of sight (a new boot, session `20261210-031233-b046`): the drone 3.05 m away in the same room, the
fan's base turned to six positions (8 minutes at the first, 61 s at the second, 15 to 25 s at the others), 82 degrees
each way in 6.1 s.

| What | Result |
|---|---|
| The same yaw across sweeps, the room empty | 0.3 to 0.7 dB per antenna and 0.2 the total at the first position, 0.5 to 0.7 at the second; 1.2 to 2.0 while the owner was near. Each antenna against the mean of the four spans 10 to 22 dB within a sweep |
| One look against the fit | 3.2 to 4.0 dB on one position, 4.6 to 4.9 on the stitched circle: the fine structure again |
| Lag | 35 to 40 ms at both positions (0.56 dB against 1.17 at 0): the second boot to say so, `align_ms` stays 40 |
| Distance from the level (25 mW, Open) | facing the drone 2.9 to 3.8 m (0.4 over to 1.8 dB under the model); looking away 6 to 8 m, since the total drops 4 to 5 dB. `Too close` (under 3 m by level) showed 9 to 21 % of the time while facing; left as it is |
| The head tracker's yaw | crept 0.43 deg/s all through the 28 minutes on the fan (the sweeps' centre; 0.007 on the boot before, on the same fan) and 0.003 lying on a desk afterwards. Why is open (see below). Left in, a pattern from one minute points another minute of the same position 64 degrees off; a 40 s Quick turns 17 degrees under it |
| A pattern on other levels, creep taken out, with the estimator | the first position's on another of its minutes: -1 degree. On a position that looks elsewhere: no bearing (confidence 0), as it must. On a later position that overlaps it: +12 with a wide spread; the later positions' pattern on the first: +16. The base was moved between them, and the fine structure belongs to the spot |
| A circle stitched from 13 s of each position, through the engine | a Quick: Rough (xerr 10, split 0.87, discr 3.1, fb 5.2, cover 83 %), and three other minutes at the first position then point +11 degrees from the aim. A Full: `Turn more`, a fan does not look up or down (`fh_field_test`) |

The drone off (the goggles' own noise, 5695 MHz, 10 MHz wide; `fh_field_test` runs Learn antennas on all three):

| Recording | Each antenna, dBm | Strongest antenna, 10th percentile over 2 s |
|---|---|---|
| ten minutes on a desk (the first boot) | -95.6, -89.3, -94.0, -90.6 (sd 1.4, 3.4, 0.6, 3.2) | -94.1, at most -90.2 |
| a fresh boot, 3 minutes | -95.7, -91.0, -92.0, -90.4 (sd 2.7, 3.8, 3.1, 4.5; single blocks to -64) | -94.5, at most -92.2 |
| 15 minutes after the drone had been on at 3 m, the same boot | -85.3, -83.0, -83.0, -82.0 (sd 0.8, 2.3, 0.7, 4.5; single blocks to -61) | -83.5, once -76.4 for 2 s |
| 14 s on another channel at 20 MHz, the drone on 37 MHz away | -91.5, -88.0, -91.2, -89.4 | -93.8 |

So the floor is not one number: it sat 10 dB higher for as long as that boot lasted after a strong signal (the
receiver's gain, by the look of it; the radio log does not say), two antennas carry bursts of other radios, and
`noise_dbm` -95 put its signal line (-85) inside the noise. On the goggles this showed as Learn antennas offering
`Too far: go closer` with the drone off and starting a run on OK. The default is now -90 and the line is a level held
for 2 s (above); a floor that is higher still is caught in the turn, where noise does not follow the head. With the
old value still in a goggles' settings (`noise_dbm=-95`) the line is -83: set it to -90.

The tracker's creep is not understood. It was there for a whole boot that began on the moving fan and absent on a boot
that had lain still before; when the goggles were laid on a desk the yaw rate faded from 0.41 deg/s to nothing in 16 s,
which reads as a tracker that learns its gyro's zero only when still, but the goggles may have been touched then. Until
that is settled: let the goggles lie still for 20 s after power-on before Learn antennas. A correction inside the app
was tried and dropped: it can measure the creep only while the goggles lie still, which is when there is none.

Not measured: a Full on hardware (its limits rest on the simulator and on the field values of xerr and split), a
calibration at the 5 to 20 m the screen now asks for, and how far a pattern carries to another place.

## What the simulator says

Twenty-four simulated goggles, 30 s hunts, 25 mW transmitter, median angular error in degrees at 15 s (p90 in brackets), layout 1
(two forward patches and two near-omni top antennas, chains shuffled). Assumptions are in `sim/fh_sim.h`; real patterns, K factors
and head shadow are unknown, so read these as which mechanisms matter, not as a promise.

| Transmitter / head | Patterns learned by Learn antennas | Generic prior (no calibration) | Perfect patterns |
|---|---|---|---|
| walking, head sweeps | 6.3 (12.8) | 67 (132) | 4.0 (6.9) |
| static, head sweeps | 9.2 (18.5) | 37 (87) | 5.1 (29) |
| static, head still | 12.5 (29) | 61 (146) | 18 (53) |
| flying, head sweeps | 18 (36) | 81 (158) | 6.1 (22) |
| walking, natural looking around | 13.5 (22) | 50 (148) | 9.6 (27) |

- Calibration is not optional for the arrow: with a wrong prior the arrow is confidently wrong. `Learn antennas` (a Full: three to four turns) gets the
  patterns to about 1.6 dB rms. A search for the aim error or the tracker drift made it worse and is not in the fit.
- The day-one finder (total power by head yaw, no calibration) gives 10 to 17 degrees for a static or walking transmitter if the head sweeps and
  the composite pattern is directional; it fails with a still head or when the four patterns add up flat.
- The 2 sigma cone holds the truth 45 to 86 % of the time; confidently wrong (confidence at least 70 and over 45 degrees off) 0 to 10 %, worst with a flying target and no calibration.
- Distance from level without a reference is off by a factor 3 to 5 (median), so only bands and a trend are honest.

Reproduce: `LAYOUT=1 ./fh_eval 24 30` after `cc -O2 -fopenmp -o fh_eval test/fh_eval.c -lm` (about 2 minutes on 16 cores), and `pnpm test` runs a small version.

## Layout

| Path | What |
|---|---|
| `core/fh_math.h` | vectors and rotations in the head tracker's frames (x forward, y right, z down, yaw right, pitch up, roll right ear down) |
| `core/fh_sh.h`, `fh_pat.h`, `fh_cal.h` | real spherical harmonics, the baked pattern table, and the calibration fit with its hold-out score |
| `core/fh_est.h` | grid filter over 1024 world directions with a level per hypothesis and a bank of three scatter ratios |
| `core/fh_ring.h`, `fh_range.h` | the day-one yaw ring, and distance bands with an honest interval |
| `sim/fh_sim.h` | the simulated world: antennas, head shadow, fading, gain steps, clipping, tracker drift |
| `app/foxhunt.c` | the program: threads, keys, status file, replay, simulated sessions |
| `app/fh_flow.c`, `hud/fh_pick.c` | PICK, TAKE and the note over the radio lease; the screens' model, keys and drawing |
| `app/fh_plog.c`, `app/fh_antmap.c`, `app/fh_axes.c` | the Phase log's state machine and Find; Map antennas; Axes check (all drawn by `hud/fh_screens.c`) |
| `phaselog/` | cov4 and its hold built for the goggles from `mods/analog/tools/iqcap`, and the vendored capture hook (`radio4/`) |
| `radio/`, `log/`, `engine/`, `hud/` | radio log parser and tail; session recorder and reader; front end, engine, calibration file, settings; the HUD |
| `tools/fhlog.c` | host tool for sessions |
| `test/` | `foxhunt.test.ts` builds and runs every C test there and the app; `fh_trace.c` writes a hunt for the HUD prototype |
| `hud/proto/` | the HUD in a browser: Underground 2 style arrow, minimap, bars, states, calibration screen; `README.md` there has the formulas the C port must follow |

## Measured on the goggles (2026-12-09, read-only, nothing installed)

The goggles sat on a speaker, still, with the O4 stack running and analog off. A hub client and a render benchmark were run from `/data/local/tmp` and removed afterwards.

| What | Result |
|---|---|
| Head tracker rate | exactly 100.000 Hz on the MCU clock, 29,978 samples in 300 s, none lost; host arrival jitter 9.3 to 10.6 ms |
| Tracker noise while still | 0.001 degree rms in yaw over 1 s, pitch and roll within 0.12 degree over 5 minutes |
| Yaw drift while still | -0.02 degrees a minute over 5 minutes (the design assumed 1 to 3), so drift is not a problem for a still head; moving drift is not measured |
| Full-screen present (`tg_ui_present`) | 29 ms a frame, all of it the scalar BGRA to NV12 conversion (14 ns a pixel): 33 fps at most, 85 to 93 % of one core even paced to 30 fps |
| Dirty rectangle | the same conversion on 640x400 pixels takes 3.9 ms, so converting only what changed fits 60 fps |
| Naive software HUD | minimap plus text 26 ms, plus the glowing arrow 113 ms: it must be rewritten with lookup tables and small rectangles |
| GNSS | firmware loads at boot and the GNSS stack runs; no NMEA log exists, so a fix is untested |

DJI's own radio log already carries the per-antenna levels: `/blackbox/<flight>/sdrs/S2Whole-*.log`, one record per millisecond while the receiver listens, four int32 dBm values (1 dB steps), written live by the firmware at about 150 to 340 kB/s, readable without our hook. In analog mode on the owner's R2 VTX (5695 MHz, a metre or two away, Wi-Fi and a speaker in the room) three poses of the goggles gave:

| Pose | yaw / pitch | antennas 0 to 3 (dBm) | sum (dBm) |
|---|---|---|---|
| on the speaker, still | 33 / 27 | -39.1 -42.4 -41.0 -39.1 | -34.2 |
| held, pitched down 33 degrees | 48 / -6 | -46.7 -39.0 -44.0 -39.4 | -35.2 |
| held, turned about 200 degrees away | -154 / 30 | -56.2 -50.6 -47.8 -57.3 | -45.3 |

A still pose holds to 0.5 to 1.3 dB rms; turning away cost the sum 10 dB and reordered the antennas, which is the front-to-back shadow the simulator assumed (10 dB) and what the day-one ring needs. A person moving near the goggles swung single antennas by 5 to 20 dB. No full turn was recorded, so no pattern was fitted.

Not measured: the radio's own four power meters (the S2Whole levels replace them for a first version), noise floors, linearity, retune time, the antenna patterns.

## Findings that shaped it

- The radio gives four 24-bit mean-power meters at 1 kHz on one clock and one common gain, so a nearby transmitter clips all four together. Meters are not calibrated to dBm.
- Tuning is 5470 to 5969 MHz in the analog hook today; 2.4 GHz is unknown. Any single receive chain or pair can be captured (OpenDJI), so phase between pairs is possible later.
- The web (teardown posts, unverified) says six SDR antennas, four receive chains: two forward-biased patches in the nose, two near-omni in the top. Which chain is which is unknown.
- GPS: a receiver and an antenna exist; a magnetometer exists behind the head-tracker MCU but is not readable. The tracker's yaw drifts. GPS course over ground while walking could re-zero it.
- Video: a full-screen `tg_ui` app on VIDEO0 is the validated route. Doom's direct framebuffer path is an optional fallback; the 3D side-by-side mode could give the arrow real depth, untested.

The research behind these (static analysis of a firmware dump, so kept out of this repository) is in `~/git/ai/foxhunt-research/` on the machine that wrote this.

## Plan

1. Hot/cold and the recorder (this version): level bar, antenna bars, yaw ring, trend, Learn antennas, the grid estimator
   and arrow, the session log.
1a. The hook's own level meters instead of DJI's log: no 100-file limit per boot ("The radio log runs out"), no 1 dB
   steps, no log latency. Next after Learn antennas is confirmed on hardware; first for anyone hunting on external power.
2. Range reference, antenna page, PICK spectrum page, More menu entry.
3. Phase between pairs. 4. Several or moving targets, GPS bearings.

First hour on hardware (the owner decides): readability of the radio log from the app, then a hunt with analog parked,
Learn antennas with a beacon (first tried 2026-12-10: "What the field says"), meter linearity, the noise floor at 20 MHz and why it rises after a strong signal, tracker drift.

## The overlay

While ANALOG shows its picture the video plane is taken, so the app opens as a full-screen overlay (`tg_ui_open_overlay`, a popup shown by core.display) until the hold has stopped the picture, then switches to full screen. The overlay gets the buttons (fixed in `34a09ef0`: the toolkit used to skip reading them when a late frame asked with no wait) and runs at 30 fps, because core.display picks up a new popup frame every 20 ms.
