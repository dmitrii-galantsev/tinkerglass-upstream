# IQ capture: four antennas at 20 MHz

**Historical tooling only.** The procedures below predate Analog 0.5. They require a matching
older tree. Neither a list lock nor these scripts grant a coordinated radio lease. Do not use
them with Radio Manager; the managed viewer rejects direct load and stock commands.

A research tool, not part of the mod. `cap4` records the raw I/Q that the analog mod's receive hook sends from the
goggles' radio: all four antennas at once, 20 MHz bandwidth, on one channel. It uses the mod's own radio code
(`mods/analog/view/radio.c`) and the hook the mod loads, so it needs the analog mod running on the goggles.
DJI Goggles 3 with firmware 01.00.1600 only, as the mod.

Fox Hunt's Phase log vendors a copy of `cov4.c`, `hold.c`, `cov4_dsp.h`, `cov4_fmt.h`, `cov4_live.h` and `run-cov4.sh`
under `mods/foxhunt/phaselog/` (AGPL-3.0-or-later, attribution in those files). They ship in this fork's
builds with their notices: see `mods/foxhunt/README.md`, "Phase log" and "Source and notices".

## What it records

`iqcap/stream.cs8`: int8, 8 bytes a sample, interleaved per sample

```
I0 Q0 I1 Q1 I2 Q2 I3 Q3        antenna 0..3
```

- 15.36 MS/s, complex baseband centred on the tuned frequency.
- At 20 MHz the radio samples at 30.72 MS/s. Each sample in the file is two consecutive records averaged byte by byte,
  `(a + b) >> 1`.
- The 8-bit values are what the radio's dump engine writes itself for three or four antennas: about its 16-bit
  samples `>> 4`.
- The receive gain is fixed for the whole file. Before recording, `cap4` adjusts it in up to six rounds of 0.4 s,
  aiming for a peak of about 100 of 127 on the strongest antenna. It prints the gain it used (-40 to +35 dB on the
  radio's own scale).

`iqcap/stream.cs8.gaps`: where samples are missing. The file is the stream's frames back to back. A gap is not filled,
it is listed here, one line per gap: `sample lost frames_missing`. `sample` is the position in the file (in samples)
where the gap is, `lost` is how many samples the radio reports missing there, and `frames_missing` counts frames lost
from the sequence. An empty list (only the header line) means a gapless recording. `cap4` also prints how many gaps
there were.

`iqcap/ring0.cs8` .. `ring2.cs8` (only with `snap`, see below): three snapshots of the radio's ring buffer, read after a
stream stops. Same byte layout, but at the radio's own 30.72 MS/s and not averaged: 737280 bytes, 3 ms each. The ring
is circular, so each file has one seam at the write position, which is not known. **Known issue:** with the current
hook (ring at `0x732f0000`) this read fails ("snapshot 0: read failed") and no ring files are written. The stream is
not affected, which is why snapshots are off by default.

## Length

The recording goes into RAM first and is written out after the stream stops: the goggles' flash cannot take
123 MB/s, and frames were dropped when writing straight to it. There is no fixed limit in the code. The buffer is
`seconds × 122.9 MB`, and with analog on the goggles have about 76-90 MB free, so **0.6 s is about the most**.
Check before going longer:

```sh
adb shell grep MemAvailable /proc/meminfo
```

Linux overcommits memory, so asking for too much may not fail cleanly; the kernel may kill other processes instead.

## Before you start

1. Root ADB: `./tg adb` (also makes SELinux permissive until the next reboot).
2. The analog mod is installed (or pushed for a RAM try: `./tg dev push analog --experimental`).
3. On the goggles: middle button > **Status** > **Switch** > **ANALOG**, and tune the channel you want, so the
   analog picture is running.
   The receive hook is only loaded while analog is on.
4. Keep **Bandwidth** at **20 MHz** (the default) in the mod's settings. `cap4` always streams at 20 MHz, and a
   10 MHz picture after a 20 MHz stream needs the radio loaded again (the service does that, but it takes longer).

The tool must own the radio while it records. `hold` does this the way the mod's channel list does: it takes the
mod's `list.lock`, waits until the service reports `state=paused` (the picture is stopped, the hook stays loaded),
runs the command, and lets go. The service then starts the picture again by itself. `hold` refuses to run the
command if the picture does not pause within 5 s.

## Build

```sh
mods/analog/tools/iqcap/build.sh            # -> out/iqcap/cap4, out/iqcap/hold, out/iqcap/cov4
```

Needs the Android NDK (r25 or newer), found the same way as `./tg dev build` does (`ANDROID_NDK_HOME`, or the newest
version in `~/Android/Sdk/ndk`). The mod's build does not compile this folder.

### With another tree's hook

`cap4` needs a hook that knows `IQP_F_FOUR` and sends `IQP_FMT_IQ8X4` frames (MacieGx's analog branch). A tree whose
`view/iq_pack.h` lacks them cannot build it, and its installed hook would not send four antennas. `build-with.sh` builds
`cap4`, `hold` and that commit's `radio_hook.bin` from a commit that has them, without changing the tree:

```sh
mods/analog/tools/iqcap/build-with.sh 6d7fe2ca     # -> out/iqcap/cap4, hold, radio_hook.bin, REV
```

On the goggles the hook is loaded for the recording only, inside `hold`, with the installed `analog_view load`, and the
installed hook is loaded again before the lock goes (`load.c` and the command numbers are the same in both trees).
`run-with-hook.sh <mhz> <seconds> <bursts> <outdir> [pause s]` does that on the goggles, from the folder with the three files:

```sh
busybox setsid sh /data/local/tmp/iq4/run-with-hook.sh 5695 0.5 4 /mnt/media_rw/sdcard0/TINKERGLASS/IQ4 > /data/local/tmp/iq4/run.log 2>&1 < /dev/null &
```

## Record

```sh
adb push out/iqcap/cap4 out/iqcap/hold mods/analog/tools/iqcap/run.sh /data/local/tmp/
adb shell sh /data/local/tmp/run.sh 5843 0.5          # MHz (5470-5969), seconds
adb pull /data/local/tmp/iqcap .
adb shell rm -rf /data/local/tmp/iqcap               # 61 MB a 0.5 s recording
```

`run.sh` empties `/data/local/tmp/iqcap` first, then runs `hold "./cap4 <mhz> <seconds> iqcap/stream.cs8"`.
Add `snap` as a third argument for the ring snapshots (see the known issue above). The picture comes back by
itself after `cap4` ends.

`cap4` prints the gain rounds, then a line such as
`stream: 7680000 samples (0.50 s at 15.36 MS/s), 1937 frames, 0 gaps (0 samples), gain 20`.

## Preview

```sh
pip install numpy pillow
python3 mods/analog/tools/iqcap/preview.py iqcap preview.png         # add "pal" for a PAL camera
```

It decodes one field from the first 90 ms (the four antennas combined, FM demodulated, sliced into lines) as a
rough check that the recording holds video, and prints each antenna's share of the power. It is not the mod's decoder.

## cov4: minutes of four-antenna covariances

`cap4` keeps 0.3-0.6 s in RAM, and every burst restarts the receiver (see "Why one stream" below). `cov4` runs **one
continuous stream** for as long as asked (minutes) and reduces it on the goggles as it arrives: per window (default
15360 samples = 1 ms) the four powers and the six cross terms of the 4 x 4 covariance, with the head attitude from
core.hub on the same clock. Nothing grows in RAM; about 0.22 MB/s goes to the SD card. It needs MacieGx's hook, like
`cap4` (`build-with.sh 6d7fe2ca` builds it too).

```sh
cov4 <mhz> <seconds> <outdir> [--win N] [--gain G | --peak P] [--dec N] [--snap MS PERIOD_S] [--bins K [--bin-every M]]
     [--buf MB] [--no-hub] [--no-keys] [--live FILE] [--impl dot|mull|scalar]
cov4 --bench [seconds] [--win N] [--dec N] [--bins K]      # the processing alone on synthetic samples, no radio
```

- **Gain.** `--gain G` uses G for the whole run. Without it, one search before the stream (rounds of 0.4 s toward
  `--peak`, default 1000 on the 16-bit scale, about 63 of 127: 6 dB of headroom for a swinging head), then the gain is
  set while idle and the stream starts with it. Nothing changes the gain inside the stream; if the radio reports a
  change anyway it is an event.
- **What can break the phases.** Every receiver start or retune is an event in the file (the gain rounds, the run's own
  tune and start), and so is every restart of the stream by `radio.c` (after a transfer error): from then on the windows
  carry the next `seg`, and the chain offsets may have changed sign. A receiver pause (the search not held: the stock
  search stops the receiver and opens a new window) starts the next `seg` too; its GAP record has the pause flag and
  the first one is an event. A **flip** record is written when a coherent pair (|c| > 0.5) turns by more than 120 degrees from its last
  coherent window within 5 ms; it names the chains that explain it (a sign per chain). None is expected inside a stream.
- **Drops are counted, not hidden.** `radio.c` keeps 128 frames (33 ms); if processing falls behind it drops frames
  and reports them as `lost` in the next frame (`overruns` in STAT). The hook's own ring overruns (`ring_lost`), frames
  missing from the hook's counter (`seq_missing`) and receiver pauses are counted separately. A window holds `W`
  received samples; `lost`/`gaps` say how many were missing inside it, and `stream` keeps the stream's clock.
- **Head attitude**: a core.hub client (subscribes only; the hub switches the MCU stream). It reconnects every second
  if the hub goes. Each sample keeps the MCU's own timestamp, the hub's receive time and ours, all CLOCK_MONOTONIC
  except the MCU's.
- **Marks**: button presses read from every `/dev/input/event*`, read only, never grabbed (each reader of an evdev
  device gets its own copy; nothing is taken from DJI's UI). Needs root and permissive SELinux, as `./tg adb` gives.
  The button still does what it does in DJI's UI: pick one that does nothing there (see the run brief).
- Options for later analysis (cut from the outdoor run, see Performance): `--dec N` writes `dec.bin`, box sums of N
  samples per component as int16 (N <= 256); `--snap MS P` writes `snap-NNNN.cs8` (cap4's format, MS <= 400 ms, every
  P s, skipped while the last one is still being written); `--bins K` adds per-window K-point FFT cross-spectra of every
  M-th block (`--bin-every`, default 16) for the per-frequency phase slope.
- `--live FILE`: a few numbers for a viewer (Fox Hunt's Phase log), rewritten ten times a second by a thread of its
  own (`FILE.tmp`, then a rename; never from the processing thread, which only adds each window's sums under a mutex,
  `cov4_live.h`). `key=value` lines: `seq` (moves at every write), `state` (`search`, `recording`, `ending`, `ended`),
  `pid`, `err` (`card`, `radio`, `room`, `mem` when it ended badly), `t_ms` since the stream started, `max_ms`, `gain`,
  `seg`, `restarts`, `pauses`, `flips`, `gaps`, `lost` (samples), `overruns`, `dropped` and `written` (bytes),
  `write_max_ms`, `queue`, `imu`, `hub` (the hub's state), and over the windows of the last 100 ms: `p` (dB x 10 per
  chain: 10 log10 of the mean power per sample minus the gain; not dBm), `clip` (per mille of components), `ph`
  (chains 1, 2, 3 against chain 0 in degrees: minus `arg C_0j`) and `co` (their coherence x 100). `p`, `ph` and `co`
  are empty while no window came.
- On exit (time up, SIGINT or SIGTERM; SIGHUP is ignored so that a closed adb session does not stop it) it stops the
  stream, writes the last window and a STAT, closes the hub connection, flushes the files and puts the stock gains back
  (`radio_close`). The last line printed is `COV4 OK` or `COV4 FAILED`.

### Files (`cov4_fmt.h` is the reference)

`cov.bin`: a 256-byte header (`COV4`, version 1, rate, window, MHz, gain, options, `t0` on CLOCK_MONOTONIC and
CLOCK_REALTIME, the hook's commit from `REV`), then records, each starting with `{uint16 type, uint16 len}`,
little-endian, 8-byte aligned. The header's gain is written at the end (the searched gain).

| type | record | bytes | what |
|---|---|---|---|
| 1 | WIN | 216 | window number, first sample (received and on the stream's clock), arrival time and stream end of the frame with its last sample, the hook's frame counter and our frame count, samples, lost, gaps, gain, segment, peak and clipped components per chain, `pw[4]`, `re[6]`, `im[6]` as int64 |
| 2 | IMU | 48 | hub sample counter, MCU timestamp, hub receive time, our receive time, quaternion w x y z (tg_hub.h) |
| 3 | GAP | 40 | frames missing, samples lost, where (received sample, stream index), arrival time, flags (1: a receiver pause) |
| 4 | STAT | 192 | once a second: radio.c's counters, CPU time, bytes written and dropped per file, time in write(), longest write, queue depth, IMU counts, flips |
| 5 | EVENT | 24 + text | time, stream index, text: tunes, starts, restarts, gain changes, hub state, end |
| 6 | BINS | 16 + 64 K | per window with `--bins`: K bins (FFT order, K up to 512) x pw[4], re[6], im[6] float |
| 7 | SNAP | 40 | a snapshot file's number, first sample, arrival, samples, lost |
| 8 | FLIP | 48 | window, pairs that turned (bit 0 = pair 01), the chains that explain it, the six phase steps |
| 9 | MARK | 32 | input device, key code (contract/device.json "keys"), 1 down / 0 up, kernel time, our time |

Pairs are 01 02 03 12 13 23; `C_ij = sum x_i conj(x_j)` (`re` + j `im`), so `arg C_ij` is chain i's phase minus chain
j's. -128 is counted as -127 (so that negating is exact). Window time: the sample clock (`stream / rate`) placed by the
earliest frame arrivals of the segment (`cov4.py` puts a line through the earliest arrival of every 2 s, because the
radio's clock and the goggles' differ by tens of ppm: milliseconds over a run of minutes); arrivals are late by the
USB transfer, so this time is late by at most about one frame (0.26 ms) plus a constant. A record is written whole
or not at all: when the card cannot keep up, whole records are dropped and counted in STAT.

### Performance

Cortex-A55 (the goggles: 4 cores, about 1.9 GHz), NDK clang 27, `llvm-mca -mcpu=cortex-a55` on the inner loops:

| path | cycles per sample | at 15.36 MS/s, 1.9 GHz |
|---|---|---|
| covariance, `sdot` (dotprod; chosen when the CPU reports it) | 6.6 | 101 M/s, 5 % of a core |
| covariance, `smull` (no dotprod) | 12.5 | 192 M/s, 10 % of a core |
| `--dec` box sums | 11 | + 9 % of a core |

Not counted: `radio.c`'s reader copying 123 MB/s (as for `cap4`). `cov4 --bench` measures the processing on the
goggles themselves; the run prints its own CPU share at the end. The card gets 0.22 MB/s plus 5 kB/s of attitude
(66 MB for 5 minutes); `--dec 32` would be 7.7 MB/s and `--snap 100 10` 1.2 MB/s, and the card's write rate on these
goggles is not measured yet (the end of the run prints it: write() busy %, MB/s while writing, longest write).
Memory: `--buf` (default 4 MB) plus 8 MB in `radio.c`, plus a `--snap` buffer (12.3 MB for 100 ms).

### Run it untethered

`run-cov4.sh` does for `cov4` what `run-with-hook.sh` does for `cap4`, but detaches at once so that the USB cable can
be pulled, waits, and always puts our hook back:

```sh
adb shell 'cd /data/local/tmp/iq4s && sh run-cov4.sh 5695 300 /mnt/media_rw/sdcard0/TINKERGLASS/IQ4S/run1 --delay 60 --wait-video 120'
```

1. Started over adb, it re-runs itself with `busybox setsid` (no terminal, SIGHUP ignored, output to
   `<outdir>/run.log`) and returns. `<outdir>/STATUS` is one line, rewritten at each step. It refuses to start unless
   `getenforce` says `Permissive`, and asks again just before the capture hook is loaded (a host tool may have switched
   the mode back while it waited): under enforcing nothing is loaded, because our hook would not load back either.
2. Waits `--delay` seconds, then up to `--wait-video` seconds until `analog.status` says `video=1` (the drone's picture
   is there; it records anyway after that).
3. Inside one `hold` (the picture paused): loads MacieGx's hook, runs `cov4` for the duration (killed after duration +
   120 s if it hangs), then loads the installed hook again (stock if that fails). A trap does the reload on every way
   out: cov4 failing, the capture hook not loading, SIGINT or SIGTERM to the inner script (cov4 is stopped first and
   has up to 15 s to let go of the radio). Only SIGKILL of the scripts skips it: the capture hook then stays in the
   radio, the service starts its picture on it when the lock goes (it answers like ours), and loads its own hook if
   that picture fails twice or the next time it loads the radio; leaving ANALOG restarts the radio stock either way.
4. With `--handover S` (Fox Hunt's Phase log): once our hook is back, STATUS says `restored` (`restored stock` when it
   did not load) and the hold stays until `analog.status` says `state=holding` (Fox Hunt took its lease back) or S
   seconds have passed, so the picture does not start in between.
5. Waits up to 30 s for the picture (or the hold) to come back and writes the last STATUS: `done ok, state=viewing; <summary>` or
   `failed (...)`.

`COV4_BIN`, `COV4_HOLD` and `COV4_CAPHOOK` name the tools elsewhere (Fox Hunt's installed copies; no `chmod` then), and
`COV4_CAPSUM` the capture hook's sha256: another refuses the start. Before detaching it exits 3 when a tool is
missing or the hook's sum differs and 4 when SELinux is not permissive. `hold` waits up to 15 s for the picture to
pause (Fox Hunt hands its lease over first).

To stop early: `kill <pid>` of cov4 (`busybox pgrep -x cov4`); it ends cleanly and the hook is reloaded.
What the wearer sees: the analog picture while the script waits, then the picture stops (cov4 has the radio), and it
comes back by itself within about 15 s of the end.

### Read it on the laptop

`cov4.py summary|plot|fit|dec DIR` (numpy; scipy for fit, matplotlib for plot). `fit` models chain i's phase as
`k p_i . v + o_i`, with v the source's direction in the head frame (`R(q)^T u`, u fixed in the world; `--inverse` for
`R(q) u`), and fits the antenna positions against antenna 0, one offset per chain and segment, and the source's
direction: a grid of directions with a 3-D periodogram per chain first (the phases wrap: baselines are 1-3 wavelengths),
then least squares on the best ones.

### Tests

`test/run.sh` (host; `PYTHON` = an interpreter with numpy and scipy): exact sums against a reference for every
implementation (natively, and under `qemu-aarch64` with and without dotprod), a synthetic stream (FM, known chain
phases, a 1000-sample gap, a sign flip, tones with chain delays in the sub-bands, decimation exact, the live sums'
phases, levels and coherence), `run-cov4.sh` against fakes of `cov4`, `hold` and `analog_view` under busybox sh and
dash (every way out reloads our hook, a signal to the script included; nothing is loaded under enforcing or with a
capture hook of another sha256; the handover leaves at once when the hold is taken back, after S seconds when not;
give it `mksh` as an argument to try the goggles' shell), and `cov4.py` on a synthetic 20 s run with head motion and
a `marks.txt` (`cov4_test --write`; the fit finds the array within 3 mm).

### Why one stream

The four-antenna bursts (2026-12-10) held their phases within a burst but changed by 0 or 180 degrees per chain between
bursts. In the code: every `radio_start` that is not a continuation makes the hook's `run_iq_stream_packed` do a fresh
start (`pk_cal_align`, then `pk_start`: the ring stopped, the held O4 search **released** (`search_release` in
`pk_ring_stop`), the bandwidth code written, the search held again on a window with all four receivers on). `cap4`
tunes once (`gain_set_idle`: search released), and each of its gain rounds is such a start followed by a gapless gain
change (below); `cov4`'s rounds each tune and start. So every burst and every gain round opens a new receive window; a divide-by-two in each chain's LO that starts with either phase there would explain
a sign per chain. A gapless gain change inside a stream (`gain_set_gapless`) sends the held search to state 1, which
opens a new window too, so `cov4` never changes gain while streaming. `radio.c` continuation requests
(`IQP_F_CONTINUE`) do not restart anything. That the window opening is the cause is inferred from the code, not
measured: the first `cov4` run shows it (no flips within a segment, or flips at restarts only).

## Safety

- The tool only receives. It writes the radio's memory only through the mod's `radio.c` (gain, DC correction and
  the held search, as the picture does), and `radio_close()` puts the stock gains back when `cap4` ends.
- If `cap4` is killed, the gains may stay ours until the next picture or search sets them; leaving analog (choosing an
  O4 aircraft) restarts the radio with DJI's firmware either way.
- Write recordings to `/data/local/tmp`, never to `/system` or `/vendor`, and delete them after pulling.
- Recordings are large; keep them out of the repository.
