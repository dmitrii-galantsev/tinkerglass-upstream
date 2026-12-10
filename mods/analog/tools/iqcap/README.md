# IQ capture: four antennas at 20 MHz

A research tool, not part of the mod. `cap4` records the raw I/Q that the analog mod's receive hook sends from the
goggles' radio: all four antennas at once, 20 MHz bandwidth, on one channel. It uses the mod's own radio code
(`mods/analog/view/radio.c`) and the hook the mod loads, so it needs the analog mod running on the goggles.
DJI Goggles 3 with firmware 01.00.1600 only, as the mod.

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
mods/analog/tools/iqcap/build.sh            # -> out/iqcap/cap4, out/iqcap/hold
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

## Four antennas against head attitude

`cap4` also prints `t_mono_us <first> <last> realtime_start_us <t>`: CLOCK_MONOTONIC µs when the first and the last frame
were received (a frame is a few ms of samples, so the span is the burst plus the radio's latency), and CLOCK_REALTIME at
the start. `imulog <out.csv> [seconds]` (built with `cap4`) subscribes to the hub's IMU topic and writes
`t_mono_us,hub_t,qw,qx,qy,qz,yaw,pitch,roll`; `t_mono_us` is the hub's receive time on the same monotonic clock. It only
subscribes: the hub owns the MCU stream and stops it when imulog exits (SIGTERM, SIGINT, timeout or crash).
Run it beside `run-with-hook.sh`, then `wiggle.py` (numpy, matplotlib) lines the phase of each pair up with yaw:

```sh
busybox setsid /data/local/tmp/iq4/imulog /mnt/media_rw/sdcard0/TINKERGLASS/IQ4W/imu.csv 120 > /data/local/tmp/iq4/imu.log 2>&1 < /dev/null &
# run-with-hook.sh 5695 0.3 6 /mnt/media_rw/sdcard0/TINKERGLASS/IQ4W 0, while the goggles are swung side to side
python3 wiggle.py imu.csv outdir b01.cs8:<t_start>:<t_end> b02.cs8:...    # the t_mono_us pairs from run.log
```

## Preview

```sh
pip install numpy pillow
python3 mods/analog/tools/iqcap/preview.py iqcap preview.png         # add "pal" for a PAL camera
```

It decodes one field from the first 90 ms (the four antennas combined, FM demodulated, sliced into lines) as a
rough check that the recording holds video, and prints each antenna's share of the power. It is not the mod's decoder.

## Safety

- The tool only receives. It writes the radio's memory only through the mod's `radio.c` (gain, DC correction and
  the held search, as the picture does), and `radio_close()` puts the stock gains back when `cap4` ends.
- If `cap4` is killed, the gains may stay ours until the next picture or search sets them; leaving analog (choosing an
  O4 aircraft) restarts the radio with DJI's firmware either way.
- Write recordings to `/data/local/tmp`, never to `/system` or `/vendor`, and delete them after pulling.
- Recordings are large; keep them out of the repository.
