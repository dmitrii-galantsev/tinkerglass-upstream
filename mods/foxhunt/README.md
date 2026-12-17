# Fox Hunt (`foxhunt`)

**Requires a platform accepting Fox Hunt 0.6.x, Radio Manager 1.x and SDK 1.5 or later in the 1.x series.** Upgrade Fox Hunt and the platform together. Fox Hunt works without Analog FPV. With Analog FPV 0.6.x installed, either app can request the foreground, but only one can hold the radio. Without the manager the picker refuses the take. Local stock verification does not establish that the aircraft link works.

**0.6.0, experimental.** For Goggles 3 firmware 01.00.1600. 0.4.1 (Learn, Map, minimap, Phase arrow) ran indoors once on 2026-12-16; a disconnected bench run on `52334fb0` exercised the raw hunt meter but not automatic fallback. A disconnected bench trial on `c38a28be` recorded automatic Phase and confirmed local receiver return; handoffs to and from Analog FPV passed one bench check each. DJI air links and a cold boot of this release are not tested. **Do not use in flight.** Taking the radio interrupts O4. Leave the app, allow stock recovery to finish and verify the stock link before flight. If recovery is uncertain, power-cycle the goggles. Do not stop, update or uninstall TinkerGlass while the receiver is active.

Find where a transmitter is from the goggles' four receive antennas and the head tracker: tune the radio to a visible
frequency, do not decode, read the four per-antenna power meters, and turn them with the head attitude into a direction, a
distance band and a 360 degree heat map. A full-screen Tinkerglass app (More → tinkerglass → Mods, Fox Hunt).

## Running it

On the goggles: open More → tinkerglass → Mods, Fox Hunt, or `./tg dev open foxhunt`. No Analog FPV service, picture or aircraft selection is needed. Logs: `./tg logs --mod=foxhunt` (the app's own lines are in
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
saved one: `Quick, Rough`, `Full, Good`), Phase log, Lag check, Arrow, Minimap, Target, Logging, Real View hunt, Analog FPV (when installed), Close.

## Real View hunt

Wear the goggles, open Fox Hunt and pick a channel. Once the channel shows, press **OK → Real View hunt → OK**.
This is a one-hunt action, not a saved preference. It keeps the existing radio hold and asks DJI for the cameras-only
version of Real View (type 0, both eyes, no virtual screen). If the user's Real View type is the virtual one (type 1),
Fox Hunt asks DJI for type 0 for this view and restores the user's type after closing it. If the type setter is
unavailable or DJI refuses or forbids type 0 (for example while its wear check is away), Fox Hunt falls back to the
user's configured type with the plain toggle and restores a type only if it was changed. A
Real View that is already open as type 0 or type 1 is used as it is and left open on exit. No separate bench mod is needed. If DJI refuses or
another app has the graphics plane, **Real View unavailable** appears briefly and the ordinary hunt continues.

The HUD uses a transparent background over the front cameras, with the same channel, bars, ring, minimap and steering
arrow as the ordinary hunt. The target is 30 frames/s. DJI's virtual screen (type 1) covers the top-left of the camera
picture, so in Real View the channel badge and the notes move out of the top-left 700 by 390 pixels. DJI's own inset
still exists there in type 1 and DJI's GUI is hidden in type 0; the HUD is drawn on the free GFX1 plane in both types,
at the plane resolution actually in use (1920x1080, or 1280x720 in type 0, with the layout scaled down to match).
Back from the hunt releases the graphics plane, asks DJI to close Real View only if Fox Hunt opened it, and returns
the radio as usual. If DJI refuses that close, Fox Hunt logs the view and temporary type it is leaving ON and puts the
user's VST type back when the view turns off later. Changing channels leaves Real View. The Analog picture overlay and
the standalone `--overlay` preview do not take a channel for this mode.

**Not yet tested on hardware.** The type-0 request, type restore and the clear-corner layout are host-tested only.
Type 0's media pipeline has no GFX1 plane in the RE notes, but the readback of plane ownership in type 0 is unverified.
Camera field of view (type 0 bypasses the GDC scaler and uses the `vst_mode` sensor, type 1's background the other
sensor), lag and frame rate are unverified. Stay stationary when testing; do not rely on the camera image to walk or
avoid obstacles.

## Learn antennas

The drone on the held channel is the beacon. The screen lists the steps, says in one line what to do now and in the
next what follows, and shows the drone's level, a ring of the directions already heard and the share done.

| Step | Screen | What the engine does |
|---|---|---|
| 1 | `Antenna up, 10 m or more`: the drone's antenna upright (a whoop on its side), near eye level or far enough that the head stays level; without a signal `Turn the drone on`, and OK does nothing; `No radio levels` when the levels source gives none for 1 s (then: leave Fox Hunt and open it again) | a transmitter is heard when the strongest antenna's 10th percentile over 2 s is 12 dB over `noise_dbm` (-78 dBm): bursts of other radios do not count. Not heard: no start. Heard but under -70 dBm: `Too far: go closer` in the second line, and OK still starts |
| 2 | `Face the drone, press OK` (Left / Right: Quick or Full). More than 15 degrees off the horizon, `Too steep: step back` replaces the OK prompt even with a strong signal. OK does nothing until the tilt is within range | where the head points at OK is the drone's direction. A drone 4 m away on the ground is 25 to 38 degrees down: the turn then teaches a tilted cone of the head frame that a level head never uses (the first hunt outdoors, below) |
| 3, Quick | `Turn slowly in place`. One turn at the tilt you started with. `Keep turning: 60%. It ends by itself` | All 24 sectors of 15 degrees must fill for automatic completion. Revisit dark gaps. More than 25 degrees from the starting pitch stops coverage: `Keep your head level` |
| 3, Full | `Turn at the starting tilt` for two turns, then `Look down a little, keep turning` for one and `Look up a little, keep turning` for one | Follow the prompts rather than counting laps. The middle ring takes more than one pass. Full finishes at 47 of 52 cells: 24 in the middle and 14 each on the inner and outer rings |
| end | OK ends the turn early. The limits are 90 s for Quick, 240 s for Full or 4,096 accepted looks, whichever comes first | Partial coverage can still earn a grade. The fit uses the actual drone direction, not the tilt shown for guidance |
| result | `Done: Rough` (a Quick), `Done: Usable` or `Done: Good` (a Full), or two words for why not and what to do: `Turn more`, `Too fast`, `No signal`, `Too far`, `Too close`, `Wrong way`, `Unsteady`, `No radio`. It stays until OK or Back (60 s at most) | a pattern is saved to `data/foxhunt/cal-<profile>.txt` and used at once, unless the saved one is better: a Quick never replaces a better Full, and a draw goes to the Full (`Kept saved pattern. Try another profile`) |

`60%. Rings show tilt, not signal strength`: Full measures tilt relative to where you aimed at OK. Keep that tilt
as you turn to fill the middle ring. Looking down fills the inner ring facing the drone and the outer ring facing
away; looking up reverses them. There are no side cells on those two rings. The cursor tracks the current cell,
the chevrons point toward gaps for the requested tilt and the small arcs around the head show antenna levels.
Progress counts filled cells after the starting cell.

The engine takes a look every 40 ms, skipping looks without signal, with any antenna within about 6 dB of the
noise floor or above 60 degrees/s (`Too fast: slow down`, `Paused at 60%`). `Strong signal` is a warning only:
the drone level turns amber and the turn instructions stay on screen. Stay in place. At the end, the engine checks
that the differences between antennas changed with direction (at least 1.5 dB rms across sectors). A flat run
fails with `No signal`; a flat stretch no longer stops a turn in progress.

Scores (`engine/fh_calfile.h`, `core/fh_cal.h`): the run is split into interleaved halves of 0.5 s; each half's fit
points the other half's levels over the drone's cone, and the median error of that over 8 s windows is `xerr` (shown as
Repeat). Saved needs xerr 30 degrees or less, the two fits within 3 dB (split), a pattern spread of 1.5 dB (discr), the
level facing the drone 1 dB over the level facing away (fb) and the cells (Quick 80 %, Full 60 %). A Quick is Rough
whatever it scores; a Full is Usable at xerr 20 and split 2, Good at xerr 10, split 1.2 and 85 % of the cells with an open pattern.

Learn writes `environment=open` only for fb at least 8 dB, discr at least 3.5 dB, split at most 1.5 dB and
scatter around the fit (resid) at most 5 dB. Otherwise, or with Environment set to Indoor, it writes
`environment=room` and caps the grade at Usable. These are conservative contrast and repeatability checks,
not a way to tell where you are. Older files without the tag load with the same inference and grade cap.
A room pattern cannot replace an open one, even on a different channel. Use another profile for indoor tests.
Before replacing a file Learn saves the old bytes beside it as `cal-<profile>.txt.YYYYMMDD-HHMMSS-N.bak`
(UTC, numbered to avoid collisions). A failed backup stops the save. Limits and what the field runs gave: "What the field says" below.

The pattern is a function of the drone's direction in the head's frame (azimuth and elevation, from the full attitude:
pitch and roll are in it, here and in the estimator). It knows nothing of where the user stands: walking during the run
smears it, and the hunt shows bearings from the user, not a position.

What it does while open (`app/foxhunt.c`): a tail thread reads DJI's `/blackbox/<flight>/sdrs/S2Whole-*.log` read-only
every 20 ms while the radio is not held by Fox Hunt; while its hold owns the radio it reads Fox Hunt's hold `levels`
FIFO instead (`radio/fh_meter.c`), and falls back to the DJI log when no hold is ours (e.g. `--hunt`, overlay, stock
radio); a hub thread takes the head attitude from `core.hub` (reconnects every second when it is gone); an engine
thread cuts 10 ms blocks and runs the ring, the estimator and Learn antennas; the main thread draws the HUD at the `fps`
setting (60 by default, 30 in the overlay) with `tg_ui_present_rects`, and a map thread draws the minimap; the recorder's
thread writes the session; `app/fh_flow.c`'s thread keeps the radio lease. PICK, TAKE and the note are static: drawn
only when what they show changes. It writes `run/foxhunt/status` for Home: grey `Pick` with the last channel, amber
`Radio` with the seconds of a take, green `5695 · 10` with the level while hunting, and a note's tone and text. On
leaving it lets the radio go, gives the screen back, stops the threads, closes the session (final `meta.txt`) and leaves
a grey `Off` row with the last channel (no `pid=`, so Home keeps it). Without a radio log, a channel or the head tracker
it keeps running and says which is missing. `foxhunt --hunt` skips the radio and hunts on whatever channel the radio is
on (the old way); `--overlay` uses the passive overlay.

The minimap requests a new picture about 20 times a second while turning at 60 fps, 10 when still. A busy worker skips
requests rather than queueing them. Learn and Phase replace the hunt screen, including the map. A grey arc on the rim
is a direction not yet sampled; turn through it with a signal. Only single-bin gaps are bridged, for display only.
The heat inside is the estimate, not sweep coverage. Changing channel clears the old peaks.

`FH_PROF=1` in the environment logs frame times, draw time per element and the present's parts to `foxhunt.log` and TXT
records every 2 s; `FH_PROF=2` also feeds a moving fix, to measure the arrow and the minimap without a transmitter.
`mapdraw` measures the worker, `map` the HUD copy and `mapage` the age of the displayed picture on each hunt frame
since the HUD sent its inputs to the worker, before presenting. All three give count/mean/max in µs. The regular HUD
and STAT records do not measure the worker separately. The new map cadence and cost are unverified on the goggles.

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
`level_db`, `ant` (the four antennas), `bearing_source` (Levels, Phase, Rough, Spread or CP), `conf`, `az`, `el`, `range`, `dist_m`, `cal` (`None`, `Quick, Rough`, ...), `radio`
(the lease's state), `fps`, `marks` and `phase` (the panel's Phase log value: `Off`, `Auto soon`, `Auto saved`, `Auto failed`,
`Auto skipped`). Learn antennas (`cal`) has the rows `Mode`, `Now` (the line that says what to do),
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
`ui_run {"script":"..."}` and `ui_close`. The host suite exercises the real supervisor with a synthetic radio (`test/fh_radio_stub.c`).

## Holding the radio

Build with `./tg dev build --experimental` to include alpha Fox Hunt. The coordinated versions for this
platform are Fox Hunt 0.6.x, Analog FPV 0.6.x and Radio Manager 1.x.

Starting over a live Analog picture remembers where to return. Back requests Analog's last tune, not the channel Fox Hunt picked. Each supervisor still verifies stock before giving up ownership. The return request uses Analog's `--remember` with the journal revision at yield. A newer selection, a drain or a reboot invalidates it. No return request is stored in the journal. An absent or unresponsive Analog leaves stock in place; check `foxhunt.log` for `Analog return failed`. An unconfirmed restore blocks transfer and needs recovery. Starting from digital, idle or the channel list does not schedule a return. Host-tested only.

Until the receiver holds a channel, the hunt readout says `Searching`. DJI's search frequencies remain in the session records but do not trigger calibration mismatch warnings. A held channel more than 150 MHz from the learned one triggers a warning.

Opening the picker does not tune. Select Last, an available preset or Type (5470 to 5969 MHz). Left/right changes width between 10 and 20 MHz. Search is disabled. OK requests the channel; Back cancels. The Channel panel row returns to the picker; Width retunes. Fox Hunt remembers the channel and width for Last. Passive `--hunt` and `--overlay` do not request a receiver.

Except for [the live picture overlay](#the-overlay), every live launch requests foreground from the platform before starting the UI. The supervisor checks the aircraft guard and tgd session, then takes the exclusive lease before asking Radio Manager to load the hook. The UI renews its local hold. The supervisor passes the same lease to the manager and stream workers in turn. On handoff or drain it finishes capture without restarting the meter, then asks the manager to restore and verify stock. Fox Hunt yields only after the UI and session log have closed and radio ownership has cleared. The preload checks the platform journal for orphaned ownership; `radio.owner` alone never authorizes recovery. Unsafe or stale aircraft state blocks even a reset. An interrupted or failed restore leaves ownership unconfirmed and blocks transfer rather than retrying the reset. `analog.cmd` and `analog.status` are internal filenames under Fox Hunt's data directory, not an external API.

The hold child streams all four antennas together (raw IQ8X4 with slow gain by default, CP offload and fast gain for `phase_hunt=0`) and writes `levels` in Fox Hunt’s data dir: 48-byte `ANL1`
records, one per millisecond, with mean per-antenna power `p[4]` in 16-bit sample-squared units, the receive gain in
`dB`, the channel, width and source flags (raw IQ8X4 or a levels-only CP prelude, Phase sample, reset). `radio/fh_meter.c` parses the FIFO
non-blocking and converts each sample to `10 log10(p / 2047^2) - gain - 30` dBm (clamped to -126..0, `-127` when `p` is
zero; raw buckets clamp zero to 1), the same offset as Analog FPV's `signal_db`; the noise floor measured on the goggles at gain 20-35 is about
-90 dBm per antenna. The first meter record logs a session SRC event 9 (`analog hold`) and switches the tail off the
DJI file; when the hold ends the tail reopens the newest `S2Whole` file at its end. A hold FIFO without records (for
example a FIFO still starting) leaves the S2Whole path in place.

## Headband antennas

The goggles have six antenna elements on four receive chains: the crossed nose pair (chains 0 and 1) is fixed, and the
left and right receiver (chains 2 and 3) each switch between the fold-out and the antenna in the headband. Fox Hunt
receives four at a time. The `headband` setting (`./tg config foxhunt headband=...`) selects **Fold-outs** (default),
**Left headband**, **Right headband**, **Both headband** or **Time-share**; the hold's hook sets the radio's two
switch pins while the search is held and leaves them until the stream ends. It applies to the next hold.

Changing the setting changes which physical antenna feeds the left or right receiver, so the map and learned pattern no
longer describe it. Use another **Antenna profile** for the headband choice and run **Map antennas** and **Learn
antennas** again with it. Map antennas covers the brow and fold spots separately; an active headband antenna drops when
its brow spot is covered and does not move when the arms are folded.

**Time-share** alternates Fold-outs and Both headband every 100 ms while held, so one hold samples all four side
antennas (fold left/right and headband left/right) with the nose pair throughout. It uses the raw IQ8X4 levels path (no
CP offload and no fast gain) and the hook marks every frame with the active switch mask; a transition frame is marked
and dropped. Each 10 ms `BLK` record carries the mask in its `valid` byte bits 5-6 (0 fold-outs, 1 left, 2 right, 3
both headband) and bit 7 when a block straddled a switch. While Time-share is selected the engine skips the level
estimator and calibration, logs and displays the levels, and reports no bearing. It is for comparing the side antennas
(and live samples from another transmitter, such as a nearby 5 GHz router) before choosing a fixed setting. A fixed
setting uses the calibration learned with it and still runs the bearing; a config change needs a new Map antennas and
Learn antennas in another profile.

Unlike Analog FPV, a held Fox Hunt has no picture blanking to hide a look at the other antenna, and selecting the
strongest antenna like Analog does would change the directional patterns that the bearing estimate is built on. Using
all six in one hunt for the bearing still needs the calibration and estimator to know six physical antennas; Time-share
collects the mask-tagged levels for that next step. The separate Phase recorder still captures the fold-outs; the live
Phase samples in a hold use the fixed headband setting and are disabled in Time-share (a switching antenna has no
single covariance across frames).

## Phase while hunting

The default `phase_hunt=1` enables Phase on the next hold, including after an upgrade if you have no saved value.
Set it back to 0 if levels lag or the display slows down. To keep the 0.4.3 levels-only meter, set
`./tg config foxhunt phase_hunt=0` before opening Fox Hunt, or use **Phase log > Options > Hunt**.
The change applies to the next channel hold, not to a running meter. Exit and reopen Fox Hunt to be sure.
The separate Phase recorder works in either mode.

An amber **CP** badge means the raw meter failed and Fox Hunt switched to offloaded levels for this hold.
The supervisor tries CP once if the raw worker fails to start, exits or stops updating its status for 3 seconds.
The raw worker gives up on a failed stream, two restarts within a minute, 2 seconds without usable frames,
2 seconds of mismatched gain or less than 95% of expected samples over a full minute. A single short stall
or an overrun report alone does not switch it. `fhlog csv TXT` records `hunt source=CP fallback` and the
last available raw frame, overrun and restart counts. The next hold uses your setting. If CP fails too,
Fox Hunt ends the hold.

In both modes a separate thread writes status, touches the file and logs the 10-second counters. The frame
loop only hands it the latest snapshot. Flash writes were a possible cause of delayed reads, not a proven
one. The separate Phase recorder can still overrun its buffer if its consumer runs late.

`overruns` counts incoming frames discarded because the local 128-frame queue was full, not USB
errors. `consumer dropped` is that count as a percentage of received frames in the reporting
window. `ring lost` measures samples lost upstream at the hook. In 11 complete reporting windows
on a disconnected bench, 2,647 of 429,507 frames (0.62%) were discarded locally, with at most
0.02% hook loss and no restarts. The raw meter stayed up. The counters cannot distinguish a
slow consumer from a scheduling delay or a burst of queued transfers. Making the queue deeper
would add memory and allow older samples to steer the display.

Keep the folding antennas up and sweep slowly about 60 degrees either side of the suspected direction.
No calibration or recording is needed. The channel badge says **Phase** when the arrow and map heat use
Phase (**Phase only** without calibration). **Rough** and **Spread** are warnings only: the direction still comes from levels. No badge
means levels alone. Distance always comes from levels. The rim still shows level coverage, not phase quality.

- A Phase fix needs at least 75 degrees of level sweep, R at least 0.70, a lead of at least 0.20 over the next
  lobe, and both half-sweeps and the whole within 15 degrees.
  At most 24 degrees of the scan may score within 0.05 of the best grid point. A fix must pass for a
  second, staying within 10 degrees of its first bearing. A calibrated, unambiguous level fix above 60
  confidence vetoes a Phase answer more than 25 degrees away only if the level samples span at least
  45 degrees of yaw in the last 10 seconds. Each veto starts a `hunt level veto` line in the TXT log.
  High nose-pair spread can occur outdoors during a good sweep. It remains in the log and can label a
  rejected fit **Spread**, but never rejects one by itself.
- The horizontal direction is a vector average: Phase has weight 1 and the level bearing gets up to 0.2
  according to confidence. Without a calibrated fix, Phase alone gives the horizontal direction and
  elevation is level. Otherwise elevation stays with the calibrated fix. The heat width follows the peak
  with a 15 degree floor. Pips show R scaled by 15 / width, not a probability. Switching sources clears held heat but keeps the level ring.
- The meter uses the existing `gain_frame` controller rather than the hook’s fast gain loop: each gain
  change resets the fit, so following short fades would break up a sweep. It computes covariances over
  one millisecond bucket every 10 ms. It uses the same power scale as the other buckets:
  `256 * pw / n` for byte IQ. The seven spare bytes in a level record carry angles
  (one byte per turn) and coherences (six bits each) for 01, 12, 13 and 23. Gaps and clipping skip Phase,
  not levels. No extra files are written. The engine waits 100 ms for attitude, then fits against the original
  hub samples using the same +40 ms correction as Phase log, once. `phase_min_coh` applies; the other
  capture options do not change this stream.
- Two overlapping fits start 10 s apart. The newer takes over with a split; the older expires
  after 20 s. A gain change, stream restart, re-zero, lost tracker or more than 2 seconds without fresh
  observations clears Phase. After half a second without observations Phase stops steering but keeps the
  sweep until the 2-second limit. Repeat the sweep after moving. Learn, passive modes and the
  separate Phase log do not use this fix.

Host replay of twelve captures at the recorded gain, with a test level bearing of 0 and confidence 60:
Phase steered on 48 of 104 updates in the outdoor circular-transmitter run at 15:44:52 UTC on 2026-12-16,
starting at 5.981 s. Its bearing before blending ranged from -111.59 to -109.02 degrees in tracker yaw.
The shorter second sweep and both indoor runs never steered. Two other outdoor runs steered: Air65 manual
(212 of 650) and 084632 (90 of 1036). These are not surveyed bearings. USB load, gain changes while
walking and fallback still need a bench check.

The old meter and recorder ran at different times. The 16 adjacent half-second antenna medians in
the Air65 session differed by at most 3 dB. Motion, fades and gain changes make this a poor check
of absolute power. The raw meter and covariance paths agree on identical constant IQ in the host test.

## Phase log

From a held channel open the panel, **Phase log**, then **Start**. The supervisor reaps the meter worker and starts a raw IQ8X4 worker on the same channel and width without releasing the lease or reloading a hook. Radio Manager's `radio_hook.bin` supports this format when CP combining is off. The recorder reduces four simultaneous complex samples to six cross-covariances per window. The app pauses the hunt engine, not its lease. **Mark** adds a monotonic timestamp. **Stop** flushes the file and resumes the meter under the same supervisor. Exit or a lost lease ends the job; no detached shell runner or PID-based stop from the UI. A log ended that way is marked interrupted in `STATUS` (below), not done. **Find**, **Map** and **Axes** remain available without starting capture.

### Phase arrow

Stand still with both folding antennas up. Keep your hands clear, face the target and turn slowly about
60 degrees to either side. The dial counts down the degrees left to reach 45 degrees of level travel, rounded
up (within 25 degrees of level in pitch and 15 in roll). A full turn is not required. Up is ahead, positive
angles are right. The faint arrow and **Next** show the best alternative more than 30 degrees away.
R measures phase agreement from 0 to 1, not probability. The arrows replace the antenna drawing while recording,
except in Map.

- A margin below 0.20, disagreement between the two halves of the sweep, or **Spread** turns the arrow
  amber. **Rough** and a wedge mean the two halves and the whole fit all agree within 15 degrees despite the
  warning. The wedge shows that tolerance, not an accuracy guarantee. Otherwise the warning says **Low confidence**.
- **Spread** means the nose antennas' relative phase has a circular standard deviation above 30 degrees.
  It can warn even before there is a bearing. A head turn, tilt or deep fade can cause this; it does not
  prove a wall bounce. Move away from walls and repeat the short sweeps facing the target.

This is an experimental fit for a stationary source, not a compass or a flight aid. The layout in `contract.json` (`phase`, forward/right/up in cm from chain 0) fits two outdoor sessions on one unit, not a survey. Both folding antennas have the same forward offset. `test/fh_phase_test.c` checks the fit against independent leave-one-capture-out predictions for 084011 and 051046 using mean poses and pair resultants in 10 degree yaw sectors within 60 degrees of the predictions. These are not surveyed directions. The model assumes a source 10 degrees below the horizon. It uses the whole 3D attitude, including tilts, but counts only level poses toward the sweep. The live thread samples at most 100 windows per second, skips gaps, clipping and gain transitions, and rejects pairs below `phase_min_coh` or with either chain more than 10 dB down. For each yaw on a 2 degree grid it accumulates the coherence-weighted phase residuals of 12, 13 and 23. The mean of their resultant lengths removes three independent constant phase offsets. A local quadratic fit refines the peaks. A new gain or segment starts over. Neither the reference aim nor the hunt's estimate enters the fit. The new display has not run on goggles.

The live scan keeps at most 32 consecutive groups of accepted samples, merging neighbours when full. It splits
at the group boundary nearest the midpoint. Each half needs at least 22.5 degrees of level sweep. `split` in
`phase.live` is the largest wrapped difference between the halves and whole fit, absent without two fits.
`spread01` is measured separately over at least 30 coherent observations of pair 01, without the relative power
gate or a pose requirement. Both reset with the fit.

`phase.live` gives `sweep` and, once ready, `bearing=best,R,next,R` in the hub's yaw frame. `tg ui` shows `plog.sweep` and `plog.bearing` (the same four numbers, space-separated, relative to the head). `cov4.py bearing` uses the same layout and estimator on a saved directory; its whole-log sample clock correction can differ slightly from the live batch clock. Use `--from` and `--to` in seconds to isolate sweeps before a cover or a change of position.

### Options

Set Channel and Width before entering Phase. In Ready, choose **Options**, Up/Down to select, Left/Right to change, OK to save all, Back to cancel. The same integer fields are in mod settings and `tg config foxhunt`. Changes apply to the next capture; they do not modify an active run. Use the config command for large bias adjustments.

| Key | Range | Default | Meaning |
|---|---|---|---|
| `phase_gain` | -40..40 or 41 | 41 | dB on receiver scale, 41 searches once and then holds |
| `phase_seconds` | 5..600 by 5 | 120 | Requested duration, shortened for the file cap |
| `phase_window` | 1..10 | 1 | Covariance integration in ms, 15,360 samples per ms |
| `phase_smooth` | 0..1000 by 25 | 100 | Tracking time constant in ms; zero disables smoothing |
| `phase_min_coh` | 10..99 | 60 | Minimum coherence in percent |
| `phase_gate` | 5..180 by 5 | 35 | Angular outlier gate in degrees |
| `phase_ref` | 0..3 | 0 | Display reference; other chains shown in ascending order |
| `phase_a1`, `phase_a2`, `phase_a3` | -18000..18000 | 0 | Measured bias relative to A0 in hundredths of a degree, subtracted before display |
| `phase_hunt` | 0 or 1 | 1 | Next hold: 0 offloaded levels, 1 raw levels plus Phase |
| `phase_auto` | 0, or 5..60 by 5 | 0 | Seconds of one automatic log on each newly held channel; 0 is off (below) |
| `phase_mb` | 8..256 by 8 | 128 | Hard per-capture `cov.bin` limit in MiB |

To keep the 32-setting limit, `phase_hunt` replaces `phase_period`. Live output and reduction now use the former default of 100 ms. The live output always carries all six pair rows; the former `phase_detail` switch gave its place to `phase_auto`, since a mod has at most 32 settings.

During recording the head views and Map use the attitude at the middle window of the live batch plus 40 ms (`phase_align_ms` in `options.txt`). The live thread holds one period for the tracker to catch up. It interpolates between hub samples, never across gaps over 50 ms. `cov.bin` keeps the original timestamps. `cov4.py plot` and `fit` apply the shift to Fox Hunt logs, not standalone IQ captures. The hunt's level alignment is separate.

The dials leave out pairs containing a chain more than 10 dB below the strongest, even if its coherence is high. When the reference chain fades all three dials can go blank. Levels and the raw log still include those chains.

With **Mark** selected, press Up to cycle `clear`, `left`, `right`, `nose`, `centre`. OK writes `mark <number> <monotonic_us> <word>` to `marks.txt`. For a cover (left, right or nose), press OK at contact and again at release. The lines end in `start` and `end`; Up waits for the end before switching spots. Right, OK still stops the log.

For **Start**, **New log** and **Retry**, face the drone before pressing OK. The start needs a live tracker. `reference_yaw` in `options.txt` is that aim in degrees in the hub's frame, not the screen's re-zeroed yaw. Automatic logs have no aim. If the recorder goes 500 ms without attitude, **No tracker** appears and `imu_lost_ms` records the first warning in milliseconds from recording start. IQ recording continues.

### Automatic log

`phase_auto` is off (0) by default. Set to 5..60 s, Fox Hunt records one Phase log of that length each time the radio is held on a channel and width it has not tried yet, then closes the Phase screen and the meter runs again. It is the same supervised capture as **Start**, with the same file cap, free-space rule and `options.txt` (`phase_seconds` is the automatic length, `trigger=auto`); `phase_seconds` still sets the length of a manual log.

- It starts only after the plain hunt screen stood for 3 s with the radio held: never in the picker, during a take or a search, with the panel open, during Learn antennas or while the Phase screen is in use. The Phase row and the `tg ui` field `phase` show `Auto soon` while it waits.
- The screen opens on its own and says the log is automatic. **Stop** (Right, then OK) and **Mark** work as in a manual log. A saved log returns to the hunt; a failed one stays on screen with its reason.
- One attempt per channel: after a saved, stopped, failed or skipped log, or a lost radio, nothing starts again until another channel or width is held. Taking the same channel again starts nothing, and neither does switching `phase_auto` on while a channel is already held. A restart of Fox Hunt forgets the attempts.
- A card with under 300 MiB free or enforcing SELinux skips the log (`Auto skipped`, one line in `foxhunt.log`), without opening the screen.
- Leaving Fox Hunt during any Phase log ends it as interrupted: the app notes it and gives the lease back, and the supervisor closes the file (`STATUS`, below). Every start, end and skip is a `phase auto:` or `phase log:` line in `foxhunt.log` and the session, and the session is synced to the card when a log ends.

The helper is `app/fh_auto.h` (state only, no I/O), driven by `plog_auto()` in `app/foxhunt.c` once per loop; `fh_plog_auto()` and `fh_plog_leave()` in `app/fh_plog.c` are the entries. It adds no receiver command: the supervisor sees an ordinary `phase` request with a shorter duration.

The SD card needs at least 300 MiB free. Each new directory under `tinkerglass/foxhunt/phase` holds `options.txt` (channel, width, the settings used and `trigger=manual` or `auto`), `cov.bin` (raw window covariances, attitude and events), `STATUS` and optional `marks.txt` (4,096 marks including map transitions). Old captures are not automatically deleted. The last live snapshot replaces `run/foxhunt/phase.live` atomically, not an append-only stream. `rate` is received MS/s. `pairij` gives j minus i in degrees, coherence, and continuous tracked degrees. `valid` is a bit mask in 01, 02, 03, 12, 13, 23 order; zero coherence means unavailable, not a measured zero angle. `tg ui state` on the Phase screen includes `plog.deg`, `plog.ref`, `plog.msps`, levels, coherence and marks.

`STATUS` is one line, written by the supervisor, and says how the log ended:

| `STATUS` | Meaning |
|---|---|
| `starting` | Running, or nothing closed it: read it as incomplete |
| `done ok` | Ran its full length, or **Stop** ended it; the worker closed the file and exited clean |
| `interrupted guard`, `lease`, `handoff`, `app`, `service` | Cut short because the radio had to go back (aircraft guard, the lease ended as when leaving Fox Hunt, the platform gave the radio to another app, the app went away, the receiver was stopped). The worker closed the file and exited clean, so the windows up to the cut are usable; the reason is the first one the supervisor saw |
| `failed worker` | The worker exited with an error or had to be killed, also when it was being cut short. A log cut before its first window is this, since the worker reports no data as an error |
| `failed timeout` | The worker ran past its length plus 15 s, or did not end within 15 s of **Stop** |
| `failed start`, `failed busy` | The worker could not be started; another log was running |
| `failed supervisor` | Written by the app: the hunt lost the radio and 4 s later the supervisor still had not closed the log (it died) |

A cut is never `done ok` and a failure is never `interrupted`. A worker that does not end within 3 s of being told to (`foxhunt_phase_quit_ms`) is killed before the supervisor checks whether restoration is safe. In `foxhunt.log` and the session the app writes `phase log: saved`, `failed: <why>` or `interrupted: <why>`, following `STATUS` where the supervisor has written it.

The dial estimator drops clipped, gapped or gain-transition windows. It weights unit phasors by squared coherence, removes angular outliers on a second pass, requires a majority and at least three usable windows, and smooths along the shortest arc. A new segment, gain or invalid interval resets tracking. The synthetic test (`test/fh_phase_test.c`) at fixed seed uses unequal amplitudes, additive noise, 15 corrupted windows of 100 and a 7.25° bias. Six pairs had 0.015631° maximum absolute error and 0.009159° RMS in that test. **Not a hardware accuracy claim.** A single phase reading is not a bearing.

### Source and notices

See `ATTRIBUTION.txt`, `NOTICE`, `LICENSE`, `THIRD-PARTY-NOTICES`, `receiver/view/LICENSE.OpenDJI` and `phaselog/SOURCE`. Preserve MacieGx, OpenDJI, AGPL and MIT notices. The iqcap-derived files ship in this fork's builds; keep these notices with every copy. Provide corresponding source and the platform build revision alongside downloads.

### Map antennas

**Phase log > Map** matches receiver chains to physical spots. Choose the transmitter polarisation first (`map.step=polarisation`). `Circular` (LHCP or RHCP) skips Fold down, Unfold and both Tilt steps, not the covers or the Phase Sweep. `Unknown` and `Linear` keep all steps. The choice belongs to this map, not to Learn or the saved calibration. Redo asks again.

Start with Still: `Face the drone, keep still`,
`Antennas up, hands down`. Keep **all** antennas clear. Still is the reference for every cover; if you skip it,
choose `Redo` to take it or `Skip` to pass over the spot. A hand already on an antenna during Still can spoil the run.

For each spot (Fold L, Fold R, Brow L, Brow R, Nose), follow the large prompt, not the name in the step list.
Sample times below assume one update per 100 ms (`app/fh_antmap.c`, `app/fh_antmap.h`).

| Bar | Prompt | What passes |
|---|---|---|
| `Wait` | `Hands off, keep still`. `Wait for the cover prompt. Keep facing the drone` | As in Still, 15 samples (about 1.5 s) within 4 degrees of the starting pose on each axis. Each chain must span at most 4 dB after excluding its highest and lowest reading. The four changes in median level since Still must span less than 8 dB |
| `Now` | `Cover the left antenna` or `Cover the right antenna` (`Wrap your hand around it`), `Cover the brow, left half` or `Cover the brow, right half` (`Flat hand from the side`), or `Cover the nose bridge` (`Two fingers from below`) | 10 s to trigger, including 800 ms to react before checks start. The same chain or nose pair must pass the gap test below for 5 consecutive samples. Stay within 7 degrees of the pose at the prompt on each axis |
| `Hold` | `Keep it covered`. `Stay still until Let go` | 20 samples (about 2 s). The median levels and at least 15 samples within 7 degrees must confirm the same chain or pair. Beyond 9 degrees the hold fails at once |
| `Let go` | `Let go, hands down`. `Face the same way as before` | Within 6 s, return within 7 degrees for 10 samples (about 1 s). Each hit chain must return to within 4 dB of its own baseline (median). Other chains can drift; the gap test applies during the cover, not after release |
| `Done` | `Hands off` | The verdict stays for 1 s, then the next step starts automatically |

Still and each hands-off baseline also need a usable signal: every chain at least 12 dB above the floor on the
hunt meter, or gain below 30, at least one valid pair and no clipping during Phase.
If Wait stalls, uncover every antenna and face the original direction. `Levels vary` means the readings have not settled. Map cannot tell a reflection from movement
or a hand on the wrong spot. Skip if needed. The new checks have only run on the host.

The gap is the largest drop minus the next largest. For the nose, Map first checks whether the second drop beats
the third by at least 5 dB, identifying a pair. A common gain change alone cannot pass. The gap must be at least
5 dB and at least 3 dB above the hands-off span of each candidate. More than 5 degrees from the prompt on any axis
requires an 8 dB gap for that sample. The numbers under the chains use up to five recent readings during a cover.
The ring appears only when Hold starts and stays on the same chain or pair until Let go. A confirmed gap of 8 dB
earns `sure`, otherwise `likely`; a single chain at the nose is at most `likely`. Motion, a failed return or an
ambiguous hold gets one automatic retry. `Again` repeats a step; Back leaves Map without saving.

Next come Fold down and Unfold, then Tilt left and Tilt right (20 degrees of roll either way, then the opposite way).
Wait for the prompt before moving. `Done` starts selected. Press it after moving both antennas and taking your hands away; pressing it
before the 20-sample baseline settles gives `unclear`. Only a Phase recording adds a final 10 s Sweep.

A direct cover gives 4 points for `sure`, 2 for `likely`. A clear fold affecting at most two chains with a confirmed
return can add one point to matching covers. A tilt pair can add one to a matching nose cover. Neither
subtracts points or fills a skipped spot. A chain goes to its best place when it leads by at least one point.
Only a `sure` cover leading by at least two stays `sure`. A spot that identified a chain but lost the placement says `not placed`. No reaction is `not ours`; skipped or unclear is `open`. The end says, for example,
`3 of 4 placed` and the map in words; `Save` writes `antennas.txt` (radio log's levels) or `antennas-phase.txt` (in a
log, cov4's), whole, by rename; `Redo` starts again. Every phase is a line in `foxhunt.log` and the session
(`map <step> <phase> t=<us>`). `cover` and `release` mark cues, not detected hand contact; `map.phase` still calls
the cover cue `act`. Each verdict records base, hold, release, drops, attitude and points; the whole table goes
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
`saved`, `failed`), `plog.why`, `plog.auto` (`off`, `wait`, `rec`, `saved`, `failed`, `skipped`: the automatic log of
this channel), `plog.step`, `plog.t_s`, `plog.seg`, `plog.restarts`, `plog.pauses`, `plog.flips`,
`plog.lost`, `plog.gain`, `plog.marks`, `plog.dir`, `plog.imu_hz`, `plog.level`, `plog.unit` (`dBm` or `dB`),
`plog.phase`, `plog.coh`, `plog.find`, `plog.drop`, `plog.find_chain`, `plog.yaw`, `plog.pitch`, `plog.roll`; while
Map runs `map.on`, `map.step`, `map.n`, `map.phase`, `map.bar`, `map.src`, `map.base`, `map.drop` (dB under the base
now, smoothed during a cover; the step's drops at its verdict), `map.roll`, `map.verdict`, `map.result`, `map.hit`, `map.place` and `map.conf`
(six words in the places' order), `map.placed`, `map.saved`, `map.steps` (every step's verdict) and `map.last` (the
step decided last, its four drops and verdict). While Axes runs: `axes.on`, `axes.step` (`still`, `tilt_r`,
`tilt_l`, `up`, `down`, `turn_r`, `turn_l`, `aim`, `round_r`, `round_l`, `summary`), `axes.phase`, `axes.bar`,
`axes.yaw`, `axes.pitch`, `axes.roll` (against Still's), `axes.verdict` (`ok`, `rough`, `reversed`, `mixed`, `small`,
`skipped`, `drift`, `shaky`, `none`, `more`), `axes.result`, `axes.rest_drift`, `axes.drift`, `axes.scale`,
`axes.passed`, `axes.saved`, `axes.axes`, `axes.steps`, `axes.mark` (the mark's azimuth and elevation against the head).

The bench trial covered one normal automatic save. Interrupted and failed endings, Find, Map and Axes remain unverified on goggles.

## The arrow and the sweep

These are the level estimates used when Phase has no confident fix.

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
  put the sweep 70 and 110 degrees off). A Full graded Usable outdoors on 2026-12-15 on the previous build;
  that grade does not establish bearing accuracy.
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
  Fox Hunt again` (SRC event 8). A retune takes about 11 s without levels, hence 15. This applies to the S2Whole
  fallback: while Fox Hunt's lease holds the radio, levels come from Fox Hunt's hold `levels` FIFO and DJI's stopped
  logger does not matter.
- The hook's own four-antenna levels are now delivered by Fox Hunt's hold child through that FIFO (see "Holding the
  radio"); the standalone 1 kHz RXDFE meter and a calibration with a known transmitter remain in the plan.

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
cc -O2 -o fhlog tools/fhlog.c log/fh_logread.c
./fhlog check <session>; ./fhlog info <session>; ./fhlog csv EST <session> > est.csv
adb pull /mnt/media_rw/sdcard0/tinkerglass/foxhunt/<session> .
```

`--replay` still compares the level estimator’s BLK and EST and shows the level arrow. For Phase, use
`fhlog csv TXT <session>`: `hunt source=` gives both candidate bearings and R values, split, nose spread,
sweep, width and readiness on each source change and once per second while steering. Angles use degrees
in the tracker frame. `ready=0` means no peak; a negative split or spread means unavailable.

`fhlog csv PH <session>` exports the packets accepted by the live fit. For offline analysis, group rows
by `t_us` (fit time). Feed the IMU history through that time, reconstruct `fh_meter_rec` with `sample_us`
as `t_mono_us` and the seven hex byte pairs as `reserved`, call `hunt_push` in order, then `hunt_fit`
with `t_us` and `min_coh`. Flag 8 resets the window, 4 carries a sample. `meta.txt` counts `drop.PH`
separately so old STAT layouts still work. The normal recording caps and low-space rules apply. Only
Phase log saves full covariance windows.

`fhlog info` counts startup records such as the saved calibration but excludes zero timestamps from the session span.

Replay: `foxhunt --replay <session> [--fps N] [--out DIR]` (host build or on the goggles) feeds the recorded inputs
through the same path as the live app, draws the HUD at N frames per second of session time (30; 0 for none), writes the
replayed session under DIR and prints `replay: N blocks, M mismatches`: the BLK and EST records must match the
recorded ones bit for bit, also between the goggles and a PC: the engine is built with `-ffp-contract=off` and calls
the `fh_m_*` functions of `core/fh_dmath.h`, never libm's exp, log, pow, sin, cos or atan (the goggles' Android 9 libm
rounds them differently from glibc). Sessions recorded by builds before that rule replay exactly only with that build on
the goggles. A session recorded by a build with other calibration rules replays its BLK records exactly and its EST
records up to the first Learn antennas whose outcome differs (the field sessions of 2026-12-10: 0 BLK differ). A session
recorded while the disk was full (log level 3 drops CHAN and KEY) does not replay
exactly. SRC events: 1 open, 2 switch file, 3 truncate, 4 no file, 5 denied, 6 IO, 7 log full, 8 stopped while held,
9 levels from Fox Hunt's hold (`analog hold`). The host build also has `foxhunt --sim <hunt seconds> [seed]`: a simulated session (2 s still, Learn
antennas in Full, then the hunt with a mark every 5 s) written through the recorder.

## Logging and outdoor calibration

Settings (`./tg config foxhunt key=value`; `log` and `log_raw` apply from the next start of Fox Hunt):

| Key | Default | What it records |
|---|---|---|
| `log` | on | every run as a session (Sessions, above) |
| `log_raw` | on | also the radio log's bytes, `raw-NNN.bin`, in the session |
| `log_cap_gb` | 8 | sessions are pruned to this many GB; a session holding a file named `keep` never is |
| `phase_auto` | 0 (off) | 5..60: seconds of one automatic Phase log on each newly held channel (Automatic log, above) |

Where the files land on the SD card (`/mnt/media_rw/sdcard0` on the goggles):

| Path | Files |
|---|---|
| `tinkerglass/foxhunt/<YYYYMMDD-HHMMSS-xxxx>/` | one hunt: `fh-NNN.fhl`, `raw-NNN.bin` (with `log_raw`), `meta.txt` |
| `tinkerglass/foxhunt/phase/<YYYYMMDD-HHMMSS>/` | one Phase log: `cov.bin`, `options.txt` (`trigger=auto` or `manual`), `STATUS`, `marks.txt` when marked |

Phase folder names use UTC like hunts. Through 0.4.2 they used local time. Pass either name unchanged to `cov4.py`; it reads timing from `cov.bin`, not the folder name.

Phase logs need the card; hunts without one go to `data/foxhunt/sessions/`. Pull and check them from the platform
checkout:

```sh
./tg adb
adb pull /mnt/media_rw/sdcard0/tinkerglass/foxhunt/<session> .
adb pull /mnt/media_rw/sdcard0/tinkerglass/foxhunt/phase/<stamp> .
(cd mods/foxhunt && cc -O2 -o /tmp/fhlog tools/fhlog.c log/fh_logread.c)
/tmp/fhlog check <session>        # OK: N records, M chunks, no damage
/tmp/fhlog info <session>         # build, firmware, records
python3 mods/analog/tools/iqcap/cov4.py summary <stamp>   # needs numpy; reads cov.bin and marks.txt
python3 mods/analog/tools/iqcap/cov4.py bearing <stamp>   # hub yaw; prints the difference from a manual aim
cat <stamp>/STATUS                # done ok, interrupted <why> or failed <why> (Phase log, above)
```

`cov4.py plot` and `fit` take the same directory (matplotlib, scipy; `mods/analog/tools/iqcap/README.md`, "cov4").

Outdoors, learn the pattern first, then map the spots:

1. Let the goggles lie still for 20 s after power-on (the tracker's yaw creep, "What the field says").
2. Drone on, its antenna upright, 10 m or more away and near eye level. Open Fox Hunt, pick and hold its channel.
3. Panel, **Learn antennas**; Left/Right picks Quick or Full. Face the drone and press OK. Turn slowly in place.
   Quick: fill all 24 sectors. Full: two turns at the starting tilt, then one looking down a little and one up.
4. On success press OK to hunt. The pattern goes to `data/foxhunt/cal-<profile>.txt` unless the saved one is better.
5. Open **Phase log > Map**. Face the drone, antennas up. Keep your hands clear during Still and every
   `Hands off, keep still` step. Cover only when asked, hold until `Let go, hands down`, then uncover completely.
   Follow the fold and tilt prompts and review the placements before choosing `Save`.

## Building and testing

In the platform checkout, `pnpm test` (or `npx tsx --test mods/foxhunt/test/foxhunt.test.ts`, about 30 s) builds and runs every C test in
`test/` and the app end to end (`fh_field_test` runs Learn antennas on the owner's field sessions when
`~/git/ai/foxhunt-research/hw/sessions/field-20261210` or `FH_FIELD_DIR` has them, and is skipped elsewhere): `--sim 20`, `fhlog check`, `--replay` with `TG_UI_CHECK_RECTS=1` and checks on a
dumped frame, a `--hunt` run with scripted keys, and the supervised radio and Phase workers with synthetic inputs. `TG_ASAN=1` adds sanitizers.

`./tg dev pack --dir=mods/foxhunt` creates the standalone `out/tinkerglass-mod.zip`. Radio Manager is a separate package, not part of this archive.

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
The 0.4.3 changes to Learn, Map and Phase, the live Phase hunt and the 0.5.0 automatic CP fallback have not run there. Open: whether the app's SELinux domain may read `/blackbox`; the radio log's
write latency in use; whether the channel message repeats (the tail starts at the end of the newest file, so until one
arrives the channel chip says "No channel" while levels still work); frame time and pixel counts on the A55 (HUD
records); the estimator's cost per block (STAT); free space and the pruning on the real card; the tick to IMU offset.
The radio lease from the app: the time from OK to `holding` and back to O4, whether the radio log's channel message
follows a hold (else the chip says "No channel"), the overlay to full screen switch over a picture (a flash of DJI's UI
between the two is expected), and whether the stream workers keep their SELinux access under enforcing mode.

## What the field says (2026-12-10, earlier build)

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

That session did not measure a Full on hardware or how far a pattern carries to another place.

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
| `app/fh_auto.h` | when an automatic Phase log is due: once per newly held channel |
| `phaselog/` | cov4 DSP, estimator and settings |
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

Not measured: the radio's own four power meters against known input, noise floors, linearity, retune time, the antenna
patterns. The earlier build read the CP's smoothed four-antenna powers from Analog FPV's
hold FIFO; with no transmitter on the goggles its floor reads about -90 dBm per antenna (gain 20 to 35), consistent with
the S2Whole field floor; its absolute scale and lag have not yet been compared with a known transmitter.

## Findings that shaped it

- The radio gives four 24-bit mean-power meters at 1 kHz on one clock and one common gain, so a nearby transmitter clips all four together. Meters are not calibrated to dBm.
- Tuning is 5470 to 5969 MHz in the analog hook today; 2.4 GHz is unknown. Any single receive chain or pair can be captured (OpenDJI), and Phase now records all six pairs.
- The web (teardown posts, unverified) says six SDR antennas, four receive chains: two forward-biased patches in the nose, two near-omni in the top. Which chain is which is unknown.
- GPS: a receiver and an antenna exist; a magnetometer exists behind the head-tracker MCU but is not readable. The tracker's yaw drifts. GPS course over ground while walking could re-zero it.
- Video: a full-screen `tg_ui` app on VIDEO0 is the validated route. Doom's direct framebuffer path is an optional fallback; the 3D side-by-side mode could give the arrow real depth, untested.

The research behind these (static analysis of a firmware dump, so kept out of this repository) is in `~/git/ai/foxhunt-research/` on the machine that wrote this.

## Plan

1. Hot/cold and the recorder (this version): level bar, antenna bars, yaw ring, trend, Learn antennas, the grid estimator
   and arrow, the session log.
1a. The hook's own four-antenna meters instead of DJI's log while held (done through Fox Hunt's hold FIFO: no
   100-file limit per boot, "The radio log runs out", no 1 dB steps, no log latency); the 1 kHz RXDFE meter and a
   transmitter-referenced calibration remain open.
2. Range reference, antenna page, PICK spectrum page, More menu entry.
3. Validate Phase between pairs on hardware. 4. Several or moving targets, GPS bearings.

First hour on hardware (the owner decides): readability of the radio log from the app, then a hunt with analog parked,
Learn antennas with a beacon (first tried 2026-12-10: "What the field says"), meter linearity, the noise floor at 20 MHz and why it rises after a strong signal, tracker drift.

## The overlay

**Live picture, opt-in.** The popup converts separate dirty rectangles in one frame. The 15 fps cap stays until synced video and head motion have been tested. In Analog FPV 0.6.x enable **Fox Hunt overlay** (`./tg config analog hunt_overlay=1`) before starting the picture. Use **All four**, **CP offload** on. Once the picture is up, open Fox Hunt normally. Analog keeps VIDEO0 and the radio. Fox Hunt draws the arrow, level, ring and minimap over the picture at up to 15 fps. Up marks, Down re-zeros, Left/Right hide/show expert numbers. Back closes just the HUD. OK does nothing: no panel, channel change, Learn, Phase capture or hunt recording in this mode. A saved antenna calibration still applies. To tune independently, turn the setting off and restart the picture, or start Fox Hunt from digital.

The small **No signal** indicator replaces Analog’s longer no-video message while the HUD is open. In any HUD without a session, expert view says **No log** instead of reporting card space. A recording HUD still warns about a full log. The popup (`tg_ui_open_overlay`) gets the buttons and hides Analog's reception HUD and quick bar. The picture's CP prelude carries four powers but not four phases. Only fresh matching CP records from `picture.levels` feed the hunt. It never falls back to DJI logs, changes grants, starts another receiver or writes a hunt to the card. No levels for 3 s (including a raw fallback), a new grant or lease, a drain or handoff closes the HUD. Without the setting, a regular hold uses the picker and takes the radio as before. A popup used when the plane is busy during that transition runs at 30 fps.

### Bench acceptance (not run)

With the owner's permission only, on a disconnected bench with no DJI aircraft, no recording or conversion and one fixed analog camera:

1. Start Analog with the setting above and tune the camera. Check `data/analog/analog.status` for `state=viewing`, the expected `freq_mhz`, and `hunt_bw=20` or `10`. Save `data/radio.journal` and the viewer PID from `run/display/gui_hide`. Let the picture settle for 30 s, then keep 60 s of `data/analog/radio.log` as baseline.
2. `./tg dev open foxhunt`. Check `./tg ui state` for hunt, `radio=picture`, the same frequency and width, and changing levels. Confirm `radio levels from Analog picture` in `run/foxhunt/foxhunt.log`. Look through the optics: the moving picture must stay visible under the arrow and map through a slow turn. Check Up, Down, Left, Right and OK; no quick bar, settings panel or retune. Run for 60 s, Back, then another 60 s without the HUD. Repeat at the other width. Check that the same viewer and journal survive and no session or Phase directory appears.
3. Compare complete 10 s windows in `radio.log` before, during and after, and the plane rate in `run/analog/service.log`. Reject if the HUD reduces sustained fields/s or display rate, worsens decoder/ring loss or sync, starts a new stream or causes visible stalls. Leave disabled until this passes. Check no-signal idle closes the HUD without a restart. With overlay disabled verify Back after a different Fox Hunt tune restores the original picture; from digital verify only stock returns. Verify stock links separately before flight.

## Real View experiments

Not tested on hardware. Bench only, nobody wearing the goggles, no aircraft connected. The optional `realview`
mod runs only on a RAM install. Its settings are separate because Fox Hunt already has
32 settings. Leave the stock double tap enabled. After each RAM start set
`worn=0 scale=0 pattern=0 mirror=0 dewarp=0 automatic=0 e0c=0` first and wait a second.
The worker ignores saved trials until it sees all experiments off.

First confirm Real View is closed and the off-head virtual permission is 0 in DJI's log.
Do not run during recording, setup, calibration, an update or a radio session. With a live
Fox Hunt safety guard, `view_type=1 worn=1` requests one virtual toggle. While the request
is armed it also redirects `libapp_util.so`'s import of `ProximityManager::getAway` to
answer not-away only when called from `VirtualLvManager::doSetVirtualLvState`; the
once-per-second flight-controller heartbeat and every other caller still read the real
sensor. It refuses and logs why if either symbol, its size or the import slot is missing.
It sets only the virtual manager's turn-on permission, not the sensor, and restores both
the permission to 0 and the original pointer and page protection on confirmed opening,
disarming, guard loss, timeout (four seconds) or exit. The proximity redirect is scoped
to the virtual manager; `view_type=0 worn=1` tries the normal toggle without that hook (and
with `e0c=1`, the EW gate below). These are requests, not writes to the type setting. Check DJI's reported type and state before
proceeding. Set `worn=0` after each attempt. Only after confirmed ON, send one test double
tap to close. Never retry a blind toggle.

For the virtual screen, first read DJI's size and set `saved_scale` to that exact percentage
(30–150, in tens). Zero refuses the experiment. In type 1 Real View set `scale` to 30–200
in tens. This requests the size from the media service and recenters once, without moving
DJI's slider. `automatic=1` limits it to a live Fox Hunt HUD. Set `scale=0` **before** closing
Real View or stopping the mods and verify the original size. The mod requests restoration on
hunt or view exit too. A crash can prevent cleanup; verify DJI's setting after a restart.
The whole inset scales, not just the HUD. The front camera is not a safe substitute for sight.

For a transparent full-panel test, enable `pattern=1` during type 1 Real View and run
`./tg dev shell /vendor/tinkerglass/current/mods/realview/bin/rv_pattern`. The separate
process requests GFX1 only if idle. Look for solid cyan upper corners, translucent yellow
lower corners and a clear centre. It releases the plane after ten seconds or on loss of the
permit. Set `pattern=0` and check the release before closing Real View. A refusal is a stop,
not a reason to stop another display client.

EW keeps its VST-switch permission at 0 while its proximity object reports away, so
cameras-only Real View off-head needs its gate overridden as well. Turning `e0c=1` (after
the worker has seen all experiments off, including `e0c=0`) preloads three exported
symbols of `libew_gls.so`: `DuVSTEnableCondition_OnGetIsVSTSwitchPermitted` (answers 1
while armed), `DuVSTEnableCondition_updateVSTEnable` (forced change so observers read the
armed getter), and `DuVSTEnableCondition__Init` (captures the condition object when EW
initialises it). EW does not call its own getter through the PLT: `libew_gls.so` holds it
in the RELRO data table filled by one packed `.rela.dyn` (`SET_64`/GLOB_DAT) relocation
(reference firmware count 1, `getter_slots` in `realview/contract.json`). Arming therefore
scans that library's readable non-executable mappings from `/proc/self/maps` for words
equal to the resolved getter (or already the preload), requires that exact count, points
them at the preload while armed, and restores the words and page protection after. A
missing or different count refuses with `binding: expected 1 EW getter slot(s), found N`;
the armed log gives the count, the real slot address and segment start, and whether the
slot was `patched` or `already the preload`.

The switch worker does not read that getter: it tests a byte that EW's
`updateVSTEnable` recomputes from EW's own proximity state. While armed, the mod therefore
also calls app_util's exported `gls_sysmode_push_proximity(0)` (the same push the proximity
timer uses; symbol `ew_push` in `realview/contract.json`) to tell EW the goggles are
attached, waits up to `push_ms` for the real `IsVSTSwitchPermitted` byte to read 1
(`proximity: EW permission stayed 0 after attached push` refuses and restores if it does
not), then lets the stock EW toggle run. EW's proximity state is runtime only: app_util's
proximity sensor and `alps_en`, the flight-controller heartbeat and `/data/us.db` are not
changed. While EW reports attached, its proximity observers see attached: the VST enable
conditions (both the worker's and the standalone one), `DuPowerManagementIdleManager`
(screen idle/sleep behaviour) and `DuExhibitPlaybackExhabitPlayer` (store-demo timer). The
other reader of the worker's byte is the toggle itself; `updateVSTEnable` also reads its
old value for change detection and its trace. No other runtime reader of the byte or of
EW's proximity object was found. Restoring pushes proximity away again (`1`) and re-runs
the update, so idle/screen sleep and exhibit return to the sensor state; the restore waits
up to `restore_ms` (2000 ms, bounded; the push is asynchronous) for the real
`IsVSTSwitchPermitted` byte to read 0 and logs `EW proximity restored (permission 0)`
or warns `EW proximity restore unconfirmed (permission N after N ms)`, and the armed
log says `EW proximity attached`. Nothing else changes and `doSetVstParam`'s GUI-hide
acknowledgement is left alone. Arming logs the stage it reached: `symbols:` when a real
symbol (including the proximity push) is missing, `binding:` when the preload was not the
one resolved or the slot count differs, `condition:` when the object was never
initialised, `proximity:` when EW did not turn permission on, then `type 0 gate armed:
symbols and binding ok, condition captured, M getter slot(s) at ..., in segment ... (patched
or already the preload), EW proximity attached, VST state N, timeout 60000 ms`. EW's own
`IsVSTSwitchPermitted change to` trace prints the stored byte; the override is the getter
value the observers read. A refused `e0c` latch clears on any poll that reads `e0c=0`
(including the all-off exit), so toggling `e0c` off and on retries. It restores the real
getter answer, EW proximity and the table pointers when the view it enabled has been closed
again (VST state back to OFF), after `gate_ms` (60 seconds), when `e0c=0`, or at exit, and
logs how many permission reads it served; it stays armed while the view is ON so the bench
can close it. For a one-shot type-0 start set `view_type=0 worn=1 e0c=1`; for a toggle by
Fox Hunt (or a stock double tap) set `e0c=1` first. `set_type` (-1 off, 0 or 1) requests
DJI's Real View type once from `VstManager::setVstTypeAsync` with source 0 while Real View
is off and logs the getter's read-back; it works even when a saved config still has a bench
switch on and the worker has not seen every experiment off yet. Type-0
plane ownership (including whether GFX1 stays free) is in the RE notes as inferred only;
check `/proc/display/plane` on the bench. Never intercept or fake DJI's GUI-hide
acknowledgement.

For a standalone HUD test in cameras-only mode, let DJI finish the switch, then with a Fox
Hunt HUD running as a popup set `mirror=1` and run
`./tg dev shell -- /vendor/tinkerglass/current/mods/realview/bin/rv_pattern --mirror`. This
copies the HUD onto idle GFX1 for up to ten seconds without showing the rest of DJI's GUI.
It drops the solid Fox Hunt background and refuses a mostly opaque frame. It stops on a
stalled popup, lost hunt or view, or `mirror=0`. Disable it and verify release before leaving.
You can also try it in virtual-screen mode; the original inset remains there.

For field of view, `read_dewarp=1` logs DJI's goggles dewarp value from `camera_get_dewarp_status`
or, when that symbol is missing, from EW's `DeviceCameraDewarp` auto object. Both return
the goggles bit only through the documented EW status mapping. Put a readback that a
fresh log shows in `saved_dewarp` (1 or 2); a request is refused unless a fresh readback
equals it. Request the other value with `dewarp` while looking at a fixed scene, set
`dewarp=0` with the view still open, check the log for the restored readback and verify
the original DJI setting. The change may persist after a crash. No aircraft dewarp setter
is called. The effect on the front cameras, if any, is unknown.
