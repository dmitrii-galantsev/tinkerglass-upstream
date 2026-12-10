# Analog FPV (`analog`)

Analog 5.8 GHz video on the DJI Goggles 3, received by their own radio. No receiver module, no PC, nothing
to solder: **ANALOG** is one more aircraft in the stock Select Aircraft menu.

```
VTX ))) the goggles' O4 radio ─ receive hook ─USB─► analog_view ─ FM, NTSC/PAL ─► VIDEO0, below the stock UI
```

Status: **experimental**, Goggles 3 with firmware 01.00.1600 (build 38460) only. On anything else the mod changes
nothing. Tested with one NTSC transmitter, on the bench and in one short flight close by. What was validated and what was not is in
[docs/safety.md](../../docs/safety.md).

## Using it

1. Middle button > **Status** > **Switch** > **ANALOG**. The first time it searches all channels (about 13 s with the
   radio's start) and shows the list, strongest first; later it goes straight to the remembered channel.
2. Another channel, or a new search: **More > Tinkerglass > Apps > Analog FPV**, or **Settings > Analog FPV > Channels**.
   The page opens on **Search again**. Below it are the channels that had video in the last search, strongest first, and
   the remembered one; **All channels** at the end adds the rest. OK on a channel tunes it, remembers it and closes the
   page. The console's Home shows whether analog is on, the channel and the picture's state.
3. Back to O4: choose the aircraft in the same menu. The radio restarts with DJI's firmware.

| | |
|---|---|
| Channels | bands A, B, E, F, R and the others of the list between 5472 and 5967 MHz |
| Antennas | the best of the goggles' four, chosen anew up to every few milliseconds |
| No signal | the noise stays visible, always: a pilot may still see something in it. DJI's message box names the channel |
| Interference | lines torn by short bursts (Wi-Fi) are replaced by the previous field's, for two fields at most |
| Recording | By default Record starts DJI's usual clip with the goggles' UI. Two experimental modes record just the analog picture instead. |
| Album | the picture pauses while a video plays and comes back by itself |
| Flying O4 | ANALOG, a search and a new channel are refused while a connected O4 aircraft is armed, and for 10 s after its link is lost |
| Sleep | no screensaver and no sleep while analog is on, with a signal or without: switch the goggles off after flying |
| Camera view | a double tap on the goggles does nothing while analog is on: DJI's camera view cannot show beside the picture, and switching it off crashed DJI's media service again and again. Analog chosen while the camera view is on closes it first; if it does not close, analog is refused with a message |

O4's link, battery and connection displays are hidden while analog is on.

### Settings

In More > Tinkerglass > Settings > Analog FPV (or `tg config analog key=value`):

| Setting | Default | What it does |
|---|---|---|
| `antennas` | Best of 4 | `2 combined` tries coherent pairs at 10 MHz. It restarts the picture. This is a bench experiment, not validated for flight. Leave full-rate recording off for the first comparison. At 20 MHz this setting has no effect: the radio picks the best of all four antennas there too (MacieGx #4; before it, the firmware allowed only two at 20 MHz). |
| `bandwidth` | 10 MHz | 20 MHz has less grain and stronger colour on a weak link, but a change of gain can freeze the picture for about half a second. The picture starts again within a second when it changes. |
| `click_filter` | on | Replaces single-sample clicks of a weak signal (white and black dots). Applies at once. |
| `temporal_filter` | on | Mixes still parts of the picture with the frame before, for less grain. Applies at once. |
| `recording` | H.264 full rate | What the next press of Record starts. `H.264 full rate` records the fields and turns them into an MP4 with a picture per field afterwards, `DJI 30 fps` DJI's clip of the screen, `Raw full rate` saves the fields for export. Only `DJI 30 fps` starts DJI's DVR. |
| `record_fields` | on | In `DJI 30 fps` mode, also save raw fields beside DJI's movie. |
| `keep_raw` | off | Keep an H.264 take's raw fields after its MP4 is made and checked. Off deletes them then. |
| `search_on_open` | on | Opening the channel page searches by itself when the last search is older than 10 minutes or found no video. Never while a picture is on air (a search stops the picture) and never while an O4 aircraft is armed. Off: only the very first entry searches. |

Every picture also writes `radio.log` beside `analog.status`: every 10 s the fields, sync, noise, signal, gain and
the samples lost to the ring and to pauses, and each break of the stream with how long it was silent.

### Full-rate recording

With an NTSC camera, the panel shows 59.94 fields/s but DJI's recorder reads the display back at about 29.97 fps.
Use the usual Record button or the shortcut bar. By default (`H.264 full rate`) it records our picture at the field
rate, without DJI's clip, and makes an MP4 of it after the take. In `DJI 30 fps` mode, **Full-rate recording** also saves the fields before they
reach the panel, beside DJI's clip. To keep only DJI's clip on future recordings, run `tg config analog record_fields=0`.
Budget about **830 MB/minute** on the SD card for the fields alone.

In the folder DJI is filling (`DCIM/100MEDIA`, then `101MEDIA` and on once DJI starts a new one), look for `DJI_0123.MOV`, `DJI_0123.TG.FLD` and `DJI_0123.TG.TXT`. Copy the fields and
text files to the PC. The text file also marks the original MOV as analog for RotorCut. A slow card may drop
fields; if there is too little space, only the fields recording stops. Neither condition stops DJI's recorder.
The analog `service.log` ends each take with the fields written and dropped and the most the RAM queue held (of 32,
about half a second). The writer runs at nice -20 and sends each field to the card as it arrives: at nice 0 it
waited for a core most of the time while a Screen Cast ran, and dropped up to 16 fields in 15 s.
The two recordings share a button, not a frame boundary: the viewer picks up recording requests asynchronously.
An interrupted or unpaired take keeps a standalone `TG_*.FLD` name in `TINKERGLASS/ANALOG` instead, and the text
file names it there.

With `Raw full rate` there is no MOV: the writer creates `TAKE-nnnn.TG.FLD` and `TAKE-nnnn.TG.TXT` in
`TINKERGLASS/ANALOG` on the card (it makes the two folders), numbered after the largest `TAKE-nnnn.*` there.
`H.264 full rate` records the same raw fields and marks the take `convert=1` in its text file; the MP4
(`TAKE-nnnn.MP4`) is made from them after the take (below). A setting change does not switch recorders in the middle of a
take. Our takes stay out of `DCIM` and have no DCF-shaped name (four characters and four digits): DJI's
scanner counted our `TGA_nnnn` files in `DCIM/100MEDIA` and set its next clip number to 1. DJI's Album does not list
our takes.

While H.264 or raw is the selected recording, the picture keeps the last half second of fields: a take begins with
the first field after the press, and the sidecar's `start=` is the press. The REC sign counts from the press too,
pushed on each second to DJI's UI as its recorder would (DJI's own counter only runs with its recorder); Home shows
the same seconds. Live H.264 encoding during the take was removed: under a live cast it lost 0 to 16 fields per take,
raw lost none.

#### H.264 after the take

Once nothing records for 2 s (no DJI recording, no take of ours, no armed O4 aircraft) the goggles turn each take
marked `convert=1` into `TAKE-nnnn.MP4`, oldest first, with their own AVC encoder: one picture per field, 640×480
for NTSC or 640×576 for PAL (lines interpolated, as `tg analog-export` scales both fields alike), 10 Mbit/s, 4:3. A
missing field lengthens the picture before it, at the same times `tg analog-export` gives. A film icon by DJI's
battery shows the percent: blue while converting, amber while a recording waits, red when a take could not be
converted; Home says the same. Any press of Record stops the conversion within a picture and the next one goes on
from where it stopped. The MP4 is checked on the card before it gets its name; only then are the fields deleted,
unless `keep_raw` is on, and a take whose MP4 does not check out keeps them. The text file then has `video=`, `converted=` with the pictures and holes. Each run
that starts encoding a take adds `convert_try=` with the field it starts at, a stop adds `convert_stopped=`, a
failure `convert_failed=`; three tries that ended in neither a stop nor a result (a failure, a crash, a hang) and
the take is left as raw fields, which Home keeps showing. A try that was cut after it had published part of the MP4
(the goggles switched off) does not count: the next run starts further on and closes it as stopped, so a long take
is converted over as many sessions as it needs. Three runs in a row that crash, hang (nothing heard for 15 s) or fail hold the
conversion until the next take. With `keep_raw` off, fields left by a cut after a take's MP4 was made are removed
once that MP4 checks out. The conversion is paced to 60 pictures a second, also with analog off, until the bench
shows more is safe. `service.log` gets a line per take with its
time and speed.

On the goggles a 36 s take took 60 s to convert with the picture on, 89 s with a Screen Cast and a viewer as well
(about 0.4 to 0.6x real time); live view and the cast stayed at 30 fps. One MP4 held 2156 pictures for its 2156
fields and decoded with `ffmpeg -xerror` without an error, so `keep_raw` is off by default; turn it on to keep the
fields of every take.

Budget about 830 MB a minute on the card until a take is converted, about 75 MB a minute after (`keep_raw`
off, the default). The card must write 13.8 MB/s for raw: V30/U3 is fine, a U1 card may drop fields. On FAT32 (most cards up to
32 GB) a file stops at 4 GiB, so a take longer than about 5 min goes on under the next number; that text file says
`continues=TAKE-nnnn` and each part becomes its own MP4. exFAT cards have no such limit.

The MP4 contains short fragments so it does not need an index written at stop. Each fragment is indexed only after
its payload has been synced. A conversion cut by a power loss keeps its fragments in `TAKE-nnnn.MP4.part` and
goes on from them at the next start; the raw fields are only deleted after the finished MP4 checked out. Recovery assumes the card and its filesystem retain what they reported synced.
See [safety.md](../../docs/safety.md#analog-recording-and-flash-writes) for which paths have run on the goggles.

```sh
tg analog-export DJI_0123.TG.FLD --check
tg analog-export DJI_0123.TG.FLD flight.mp4
```

Export needs ffmpeg with libx264; `--check` does not. It writes a 4:3, 1440x1080 H.264 MP4 and `flight.TG.TXT`.
One field makes one picture at 60000/1001 fps for NTSC or 50 fps for PAL. Missing intervals repeat the preceding
picture. A partial final field is ignored; corrupt headers, a change of standard or a timestamp gap over a minute
are refused. The default is x264 CRF 23 to keep long exports smaller than CRF 18. Keep the fields file to retain
the original pixels. Existing output files are never replaced.

## Limits

- At the default 10 MHz the sharpest edges, those of the OSD, get a faint echo.
- A change of gain costs 6-30 ms of picture. It is made rarely: when the transmitter comes much closer or goes far away.
- The picture starts about a second after a channel change, up to about 10 s when the radio has to start first.
- PAL is tested with synthetic signals only.
- From the camera to the eye it takes about 27 ms, about 6 ms more than a Skyzone 04X Pro with the same camera (NTSC; filmed
  at 240 fps).
- Three to four seconds after a picture begins the panel blinks, sometimes a few times: it is set to the camera's rate.

## How it works

**The radio.** The goggles' O4 radio is a chip of its own (Sparrow2) with several cores, loaded by a DJI service at
every boot. `view/load.c` restarts it the way that service does and adds a small program, the receive hook
([hook/hook.c](hook/hook.c)), to free RAM of its application core. O4's search for an aircraft then runs as always;
the hook has it listen on our channel, holds it there and sends the samples' phase over a USB channel the firmware
leaves unused, 15.36 million a second. One table in the radio's RAM is changed so that the search accepts all analog
channels. The search is moved off O4's channels before it starts, or the radio would link with an O4 aircraft that is on.

**The antennas.** The search listens with all four receivers at once, and each has a power meter. The hook looks at them
every millisecond and sends the samples of the strongest one that does not clip ([view/antenna.h](view/antenna.h)). A change takes effect at a
millisecond's boundary; the samples before and after it are joined in phase, so it does not show.

With `2 combined`, the radio chooses between pairs 0/1 and 2/3. It estimates relative carrier phase from the covariance of the two lanes in the buffered frame. Envelope movement and unusually large FM steps penalize a noisy lane; a clipped, silent or unrelated lane is not added. The weighted complex samples are added **before** FM detection. Three poor picture checks let a quieter pair challenge a loud one without a recurring sync tip. A sustained missing lane, repeated packing deadline misses or a ring overrun switches back to ordinary four-way selection at a sample boundary, without opening a gain window. It stays there until a fresh stream. `radio.log` counts mixed/pair frames: zero pair frames in the next full interval means ordinary selection is running. To turn the experiment off, select `Best of 4`. Gain changes can still interrupt samples; combining cannot make up missing time.

In pair mode `radio.log` also reports the first fallback reason (`packing deadline`, `missing lane` or `ring backlog`), the pair-only pack/fit/loop times, unread bytes, the observed DMA rate, and exact duplicates of adjacent nonzero lane tuples on even/odd samples. The ordinary ten-second hook average includes single-antenna frames after fallback. A continuous pair frame can reuse the preceding frame's coefficients once; a pair change, gap or open gain window forces a fresh fit.

**The picture.** `analog_view` ([view/view.c](view/view.c) has the map of its threads) takes out the receiver's DC offset,
demodulates, decodes line by line and scales every line as it comes in. It is shown on the video plane below the stock UI.
A single-sample spike in the demodulated video, which is what a click of the receiver is, is replaced by the mean of its two
neighbours (and only if it lies outside their range by more than 1.3 rad: edges are left as they are).

**The panel.** The lines are written into the picture that is on the panel, 1-2 ms before it draws them, instead of
collecting a field first. For that the panel has to run exactly as fast as the camera: its timing is set once per picture,
to the camera's field rate (NTSC 59.94 Hz, PAL 50 Hz) within a few millionths
([view/pace.h](view/pace.h)). If that fails three times, whole fields are shown instead.

**The service.** `analog_view serve` owns the radio from the moment it leaves O4 until it is back there. It runs the
picture or a search as a child process; one that dies or hangs is started again, the second time with a freshly loaded
radio. After four failures, and on every way out, the radio is restarted with the stock firmware.

**The radio for another mod.** See "The radio lease" below: while another mod holds the radio, the service only owns
it and puts it back; nothing of analog's own runs.

**The stock UI.** The preload adds the ANALOG row (below), hides what belongs to O4, and routes the Record button to
the selected recorder.

A weak burst can still carry reliable colour: the decoder checks whether its phase agrees across lines (PAL: every second line).

## Files

In the mod's data folder (`analog_dir` in [contract/device.json](../../contract/device.json)):

| File | Who writes | What |
|---|---|---|
| `analog.cmd` | UI, channel list, a holding mod | appended commands: `set-mode analog band R ch 5 freq 5806`, `set-mode digital`, `search all\|common`, `hold freq 5695 bw 10\|20 holder <mod id>` (further words ignored) |
| `analog.conf` | UI, channel list, service | `key=value`, atomic: `mode`, the remembered channel, `scan_bands` (1: a first search only of the common bands) |
| `analog.status` | service, picture, hold | `state`, `link`, `video`, `noise`, `sync`, `signal_db`, `channel`, `freq_mhz`, `standard`, `recording_s` (negative when not recording fields); a hold: `state=holding`, `link`, `holder`, `freq_mhz`, `bw_mhz`, `gain`, `signal_db`, `ant`, and for a moment `refused=<command>` |
| `scan-results.txt` | search | `band ch freq nf level est_dbm hit` |
| `radio-clock` | picture | how far the radio's clock is off the goggles', in ppm |
| `radio` | service | the boot in which the radio is ours; without a running service the UI starts one to clean up |
| `analog-enter`, `menu.cmd`, `analog-leave` | the preload | a press in Select Aircraft, on its way to the entry worker |
| `service.lock`, `list.lock` | service; list, playback | one service; the picture pauses while the second one is held |
| `flying` | the preload | there while an O4 aircraft is armed: the list and the service leave the radio alone |
| `files.lock` | whoever changes `analog.cmd` or `analog.conf` | held for the change ([files_lock.h](files_lock.h)) |
| `hold.lock` | a holding mod | the radio lease (below) |

In the mod's run folder (`run/analog/`):

| File | Who writes | What |
|---|---|---|
| `status` | the preload's entry worker | Home's row, card, LIVE line and pill ([docs/mods.md](../../docs/mods.md), Home): off (grey, the remembered channel), starting or searching (amber), a search done, the list open or a hold (blue: `Held`, `foxhunt · 5695 · 10`), a picture (green: channel, standard, signal), no video (amber), the service gave up (red) |
| `service.log` | service and its children | what they print, emptied at 256 KiB; the console's Logs shows it as Analog |

## The radio lease

The interface for a mod that wants the goggles' radio on a channel while it runs, with analog's own picture and behaviour
out of the way (Fox Hunt's client: [mods/foxhunt/radio/fh_hold.c](../foxhunt/radio/fh_hold.c)). All files are in
`analog_dir`; their names are in [contract/device.json](../../contract/device.json) (`files.analog_*`, `limits.analog_hold_*`).

1. Check `flying`: while it exists an O4 aircraft is armed and the service refuses (it checks again itself).
2. Open `hold.lock` (create it if missing) and take `flock(LOCK_EX)`; retry for a moment, the service only looks.
3. Append one whole line to `analog.cmd` under `files.lock`, as [files_lock.h](files_lock.h) `cmd_append` does:
   `hold freq <5470..5969> bw <10|20> holder <mod id>` (the id `[a-z0-9._-]`, 31 at most). The preload's worker starts
   the service if none runs. Another `hold` line retunes (about a second; no reload), except
   from 20 to 10 MHz: after a 20 MHz stream the radio is loaded again first (as for a 10 MHz picture or a search).
4. Touch `hold.lock` (`futimens`) at least every `analog_hold_touch_s`; untouched for `analog_hold_stale_s` (10 s)
   counts as a hung holder.
5. Read `analog.status`: `starting` while the radio loads (about 10 s from O4), then `state=holding` with your `holder`,
   `freq_mhz`, `bw_mhz`, `gain`, `signal_db`, `ant`. `failed` or `digital`: the radio is O4's again. Anything else, or
   another holder: the lease ended.
6. Close `hold.lock` to give the radio back. There is no release command: leaving, crashing and being killed are the
   same way out, and a hang ends by step 4.

What the service does meanwhile ([view/service.c](view/service.c)):

- It runs `analog_view hold` ([view/hold.c](view/hold.c)): the picture's stream flags and gain logic, the samples
  dropped; no screen, decoder, recorder or pacing thread. It needs no screen, so DJI's camera view is not touched.
- Nothing of analog's own runs: a `set-mode analog` line, the picture's resume included, is kept for after the lease
  (the last one wins); a `search` is refused and named in the status as `refused=<command>` until the hold's next status
  (up to 3 s); Record presses go to DJI as with O4, and a conversion of analog takes is stopped and none starts. A hold line wins over a picture asked for
  in the same round, whatever the order.
- `set-mode digital` (an aircraft chosen in Select Aircraft) ends the lease: the radio goes back to O4.
- When the lease ends, the radio goes back to what was before: the picture it replaced, or the one asked for meanwhile,
  or O4 with the stock firmware. `analog.conf` is never written by a hold, so a reboot comes up as before it.
- The guarantees of the picture apply: the armed-O4 gate, restarts (the second with a fresh radio), stock after four
  failures and on every way out, a killed service cleaned up by the preload. Home shows a blue `Held` row with the
  holder, channel and width.

## The ANALOG row

The class map is in [RE-aircraft-switch.md](RE-aircraft-switch.md). Three pointers in `libew_gls.so` are replaced from
a late thread:

| Pointer | Replacement |
|---|---|
| `DuStatusMenuUavSwitchItemMenuDataSource` vtable slot 11, `Size` | stock count + 1 |
| same vtable, slot 12, `At` | the extra index returns a copy of a stock tile with our title and picture |
| GOT entry of `DuStatusMenuUavSwitchDataSource_OnSetToSetUavType` | the ANALOG index runs our action, the rest goes to the stock setter |

## Safety

- **The mod only receives.** The hook has no command to transmit and refuses writes to the transmitter's registers.
  Whether DJI's firmware sends anything by itself while it searches for an aircraft was not measured.
- **O4 gets its own radio back.** The channel table is changed only while analog is on: every way out of analog restarts
  the radio with DJI's firmware and tables. If the service and the modded UI are both killed at once, a power cycle does.
- **DJI's radio firmware stays as it is.** The hook is only ever in the radio's RAM and is loaded anew each time analog
  starts. With the mod installed and boot start on, the goggles come back in the mode used last, analog included.
- **Known firmware only.** The UI's build number, every pointer that is replaced, and the radio firmware's words that
  are about to change are compared first. If one differs, it is left alone.
- **The panel gets its timing back.** Analog changes its blanking only, for 59.94 or 50 Hz, with DJI's own calls, and goes back to
  the mode it found when the picture ends. A timing of one's own must not stay: DJI's player would bring the panel to a standstill after a
  video. After a crash it stays until the picture begins and ends again, or a power cycle.
- No writes to `/system`, `/vendor` or any partition.

## Build and test

```sh
./tg dev build --only=analog --experimental
npx tsx --test mods/analog/test/*.test.ts      # rows, list, entry, service, picture, panel, antennas, gain
./tg dev push --mods=analog --experimental     # RAM install; a reboot undoes it
./tg logs --mod=analog                         # expect "installed: ANALOG added to Select Aircraft"
```

On the goggles `bin/analog_view -f 5843` shows a channel and prints its statistics every 2 s (leave analog first);
`analog_view load <hook>` and `analog_view stock` restart the radio with the hook or without.

## Credits

The receive hook, the sample format and the video decoder (`hook/`, `view/iq_pack.h`, `view/fm_cvbs_demod.*`) and the
way to load the hook into the radio (`view/load.c`) come from [OpenDJI](https://github.com/LAP87/OpenDJI) by LAP87 and
contributors, under the MIT licence ([view/LICENSE.OpenDJI](view/LICENSE.OpenDJI)). Thank you!

The click filter's threshold comes from [OpenDJI PR 15](https://github.com/LAP87/OpenDJI/pull/15) by 0x796935.

The display code (`view/screen.c`) is a reduced version of [PC Display](../pcdisplay)'s.
