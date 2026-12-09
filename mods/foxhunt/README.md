# Fox Hunt (`foxhunt`), design and simulation

Status: **simulation and HUD prototype only.** Nothing here runs on the goggles yet and nothing has been tried on hardware.
There is no `mod.json`, so the build and the bundle ignore this folder.

Find where a transmitter is from the goggles' four receive antennas and the head tracker: tune the radio to a visible
frequency, do not decode, read the four per-antenna power meters, and turn them with the head attitude into a direction, a
distance band and a 360 degree heat map. A full-screen Tinkerglass app (console Apps and the More menu), not a Select Aircraft row.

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

- Calibration is not optional for the arrow: with a wrong prior the arrow is confidently wrong. `Learn antennas` (48 s, beacon, four turns) gets the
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
| `core/fh_sh.h`, `fh_pat.h`, `fh_cal.h` | real spherical harmonics, the baked pattern table, and the calibration fit |
| `core/fh_est.h` | grid filter over 1024 world directions with a level per hypothesis and a bank of three scatter ratios |
| `core/fh_ring.h`, `fh_range.h` | the day-one yaw ring, and distance bands with an honest interval |
| `sim/fh_sim.h` | the simulated world: antennas, head shadow, fading, gain steps, clipping, tracker drift |
| `test/` | `foxhunt.test.ts` drives `fh_math_test.c` and `fh_eval.c`; `fh_trace.c` writes a hunt for the HUD |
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

0. Simulation, core, HUD prototype (done here).
1. Hot/cold, drawn with a dirty-rectangle present (the toolkit's full-frame one is too slow): spectrum pick, level bar, antenna bars, yaw ring, trend, a recorder of raw blocks and head attitude. The first version needs no new hook command: it tails DJI's S2Whole log for the four levels (read-only, while analog's service has the radio parked on the channel), with the hook's own 1 kHz meters as a later, finer source. The log's write latency and the 1 dB step are the things to check.
2. Learn antennas, the grid estimator, the arrow and minimap, range reference, antenna page.
3. Phase between pairs. 4. Several or moving targets, GPS bearings.

First hour on hardware (read-only, the owner decides): meter linearity against gain steps, noise floors, whether the radio parks on a frequency with live meters,
front-to-back ratio in one turn, a Learn-antennas run with a beacon, tracker drift over five still minutes.
