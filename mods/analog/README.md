# Analog FPV (`analog`)

**0.6.2, experimental.** Analog 0.6 requires SDK ^1.5.0 and
Radio Manager ^1.0.0, not Fox Hunt. The manager runs only on demand. It owns both images and
all resets, loading, remote-agent control and local stock verification. Missing manager: no new
lease. Unconfirmed return: the journal stays dirty and blocks handoff and removal. Do not delete
the markers or locks. Local verification cannot prove a working air link. The coordination tests
use simulated hardware. On a disconnected Goggles 3 bench (docs/safety.md) Analog tuned R2 through the manager,
and handed the radio to Fox Hunt; Fox Hunt's Analog FPV row opened Analog's channel matrix. Each switch showed a
confirmed local return. Not tested: a
cold boot of this release, any DJI air link, leaving Analog through DJI's aircraft selection. Reception notes
below refer to the earlier uncoordinated build.

The [radio protocol](../../docs/radio-coordination.md) requires a current tgd session even without a
peer. Selecting Analog starts `channels` (also for a remembered tune, without a popup). `ui.lock`
serializes app instances until exit; the preload checks recording state and a fresh disconnected
aircraft sample after selection. The service receives subsequent checks over an inherited socket.
If the last disconnected sample ages out during a quiet picture, the service stops the viewer
and waits up to 3 seconds for a fresh sample on the same lease. A missing or unsafe
sample, loss of authority or a handoff prevents a restart. The capped `service.log` now survives
recovery starts so a failed return can be diagnosed. Host-tested only.
Only the service can request a radio lease, with bit 0 covering GFSK restoration. A hardware worker inherits
that lease across exec. A pending switch freezes new recordings; an existing or draining recording
declines the switch. The preload pauses conversion, waits for the UI and service to close and the
radio journal to clear, and discards old commands before yielding. A crash is recovery-only.
The service passes the same lease to one manager invocation or stream worker at a time. It reaps
the worker before asking the manager to restore. Failed load or quiet requests stop the session
instead of retrying the operation. A failed or interrupted restore is not automatically repeated.

Analog 5.8 GHz video on the DJI Goggles 3, received by their own radio. No receiver module, no PC, nothing
to solder: **ANALOG** is one more aircraft in the stock Select Aircraft menu.

```
VTX ))) the goggles' O4 radio ─ receive hook ─USB─► analog_view ─ FM, NTSC/PAL ─► VIDEO0, below the stock UI
```

Status: **beta**, Goggles 3 with firmware 01.00.1600 (build 38460) only. On anything else the mod changes
nothing. Tested with one NTSC transmitter, on the bench and in flight. What was validated and what was not is in
[docs/safety.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/safety.md).

## Using it

1. Middle button > **Status** > **Switch** > **ANALOG**. If a channel is remembered it tunes straight to it; on the first
   entry it opens the channel matrix right away (no forced scan) so you can pick any channel or press **Search**.
2. Another channel, or a new search: **More > tinkerglass > Mods > Analog FPV > Band and channel** (the page's first row).
   The left rail switches between **Matrix** (default: 5x8 Band × Channel grid starting on your last channel, with a top
   **last** quick-tune bar and a **Main 5 / More 5** band pager), **Detected** (hits from the last scan, strongest first),
   and **Search** (optional one-shot band scan, or **Live Spectrum** for a continuous frequency-sorted sweep highlighting
   the cleanest channel). OK on any channel tunes it, remembers it and closes the page. The console's Home
   shows whether analog is on, the channel and the picture's state.
3. Back to O4: choose the aircraft in the same menu. The radio restarts with DJI's firmware.

### Quick bar

Over the analog picture, push the joystick **up**: a bar opens at the foot of the screen, where DJI's camera
settings open over an O4 picture.

| Tile | |
|---|---|
| Search | OK: a new search of the band, then the channel list. With a picture on air it asks for a second OK (`OK?`), as the list does: a search takes the picture away for about 13 s (9 s at 10 MHz) |
| Band | Up/Down: the band letter |
| Channel | Up/Down: the channel number |
| Frequency | what band and channel give; **OK TO TUNE** over it while they are not tuned yet |
| Signal | the picture's level, bars from its sync, NTSC or PAL; green with a picture, amber with a carrier only |

Left/Right move between Search, Band and Channel. Up/Down only choose; a choice not yet tuned shows in
amber. OK on Band or Channel tunes it; Back closes without tuning, and so does 10 s without a key. Only
channels the radio takes (5470 to 5969 MHz) are offered: band X, L1-4, D1-3, U1-7 and H8 are skipped.
In DJI's menus and panels the joystick stays theirs: the picture's process (`view/quickkey.c`) claims the key
through core.display's lease, which keeps it from the UI only while the UI shows nothing that takes the buttons.

| | |
|---|---|
| Channels | bands A, B, E, F, R and the others of the list between 5472 and 5967 MHz |
| Antennas | four of the goggles' six at a time, combined; the left and the right one each from the fold-out or the headband |
| No signal | the noise stays visible until the no-signal idle timeout (below): a pilot may still see something in it. DJI's message box names the channel |
| Interference | lines torn by short bursts (Wi-Fi) are replaced by the previous field's, for two fields at most |
| Recording | the Record button and the shortcut bar. By default it records our own picture at the full field rate (raw fields, then an MP4 or an export); with `recording=DJI 30 fps` the goggles' own recorder makes the clip: every field, 59.94 fps with NTSC and 50 with PAL (29.97 and 25 where DJI's capture is not the one we know), the goggles' UI is in it. The file lasts as long as the flight: the recorder's frame rate is set to the camera's for each recording and given back after, and the frame times of a finished recording are made even |
| Album | the picture pauses while a video plays and comes back by itself |
| Flying O4 | ANALOG, a search and a new channel are refused while a connected O4 aircraft is armed, and for 10 s after its link is lost |
| Sleep | After `idle_timeout_s` without a signal, Analog stops the picture. Select Analog again to wake it. `idle_timeout_s=0` disables idle. |
| Camera view | a double tap on the goggles does nothing while analog is on: DJI's camera view cannot show beside the picture, and switching it off crashed DJI's media service again and again. Analog chosen while the camera view is on closes it first; if it does not close, analog is refused with a message |

O4's link, battery and connection displays are hidden while analog is on.

### Settings

In More > tinkerglass > Mods > Analog FPV (or `tg config analog key=value`):

| Setting | Default | What it does |
|---|---|---|
| `bandwidth` | 20 MHz | 20 MHz has less grain and stronger colour on a weak link; 10 MHz leaves the radio more spare time. The picture starts again within a second when it changes. |
| `antennas` | All four | All four antennas combined on the goggles, the best two, or the best one alone. The picture starts again within a second when it changes. |
| `picture_shape` | 4:3 | `16:9` fills the whole panel (1920x1080), for a camera that sends 16:9: in an analog signal it looks squeezed in 4:3 (1440x1080). `Native 2x` centres 1280x960 with doubled pixels across and exact 2x NTSC height (4:3 on PAL), keeping the OSD crisp. The signal does not say which it is. The picture starts again a second or two after it changes. |
| `click_filter` | Phase impulses | White and black dots of a weak signal. `Single samples`: a sample of frequency far outside both neighbours is replaced by their mean. `Phase impulses`: a sample of phase thrown off and back goes midway (about 2.5 dB better on recordings, see [FM-CLICKS.md](FM-CLICKS.md)). `Off`. A `1` or `0` saved before these choices counts as the default. Applies at once. |
| `channel_filter` | on | All four antennas: a 6 MHz low-pass on the combined signal before its phase is taken. Applies at once. |
| `steady_black` | on | Each line takes the black level and the sync height learnt from clean lines instead of its own back porch's: fewer bright and dark stripes on a weak link and no dark band after a Wi-Fi burst. Applies at once. |
| `weak_picture` | on | On a weak link the decoder narrows its bandwidth as the noise grows (below): much less grain and colour confetti, softer detail and paler colour on small things. A strong picture is decoded exactly as with it off. Applies at once. |
| `sync_flywheel` | on | Line and field syncs are taken only near where the camera's timing puts them, and missed ones are replaced by that prediction: at the edge of range the picture stays noisy but tears and jumps by rows or fields far less often (none in the bench test at -86 dB). Another timing (a camera or transmitter restarted) is taken after a few pulses agree on it. Off: any sync pulse is taken, as before. Measurements in [SYNC.md](SYNC.md). Applies at once. |
| `hold_lost_lines` | on | Lines with nothing of the picture left (the signal gone for a moment) show the frame before's, up to two frames in a row; a weak picture is still shown as it is. Applies at once. |
| `temporal_filter` | on | Mixes still parts of the picture with the frame before, for less grain; how much follows the noise the decoder measures on the sync pulses, and on a weak link it also mends the dots that clicks leave. Applies at once. |
| `recording` | H.264 full rate | What the next press of Record starts. `H.264 full rate` records the fields and turns them into an MP4 with a picture per field afterwards, `DJI 30 fps` DJI's clip of the screen, `Raw full rate` saves the fields for export. Only `DJI 30 fps` starts DJI's DVR. |
| `record_fields` | on | In `DJI 30 fps` mode, also save raw fields beside DJI's movie. |
| `keep_raw` | off | Keep an H.264 take's raw fields after its MP4 is made and checked. Off deletes them then. |
| `search_on_open` | off | Off by default: opening the channel picker goes straight to the matrix on your last channel without scanning. When on, opening in analog mode searches automatically if the last search is older than 10 minutes or found no video (never while a picture is on air or an O4 aircraft is armed). |
| `cp_offload` | on | All four antennas: the radio's idle second core (CP, `../radiomanager/hook/cp_hook.c`) combines them instead of the goggles, and sends the combined I/Q (31 MB/s instead of 123 MB/s). The goggles still run `channel_filter` and take the phase. Without that core the goggles combine as before. The picture starts again within a second when it changes. |
| `idle_timeout_s` | 60 | No-signal idle: with `state=viewing`, `link=0` and `video=0` for this many seconds (plus 2 s confirmation), Analog stops the picture. Never while recording, converting a take, the radio is held by another mod or an O4 aircraft is armed. `0`: off. Applies at once. |

Every picture also writes `radio.log` beside `analog.status`: every 10 s the fields, sync, noise, the weak-picture level (`weak`, 0 off), signal, gain and
the samples lost to the ring and to pauses, and each break of the stream with how long it was silent.

### Fox Hunt overlay

Off by default. Enable `hunt_overlay=1` before starting a picture with **All four** and **CP offload**, then open Fox Hunt 0.5 or later. Back closes the HUD without stopping the picture. The viewer continues to own the radio, decoder and video plane. The HUD holds Analog's `ui.lock` like a popup: no new recording or channel picker until it closes. The long no-video message stays hidden under the HUD. No-signal idle still applies. No Fox Hunt installation is needed to use Analog. See [the bench procedure](../foxhunt/README.md#the-overlay); only no-signal video has been tried on hardware.

With the setting on, `analog.status` advertises `hunt_bw=10` or `20` (`0` if unavailable). The cleaning thread samples the CP prelude and that frame's gain once per millisecond. It hands batches of ten ANL1 records to the normal-priority writer for a nonblocking write to `picture.levels` beside `analog.status`. No additional USB traffic or IQ file. The writer drops batches rather than wait for a reader. Without CP frames there is no stream. This FIFO is separate from the hold interface.

### No-signal idle

With no picture and no link for `idle_timeout_s` (60 s by default) Analog goes idle to save battery. The signal
test is the same one behind DJI's "No video signal" message (`view/video.h`): `analog.status` says
`state=viewing`, `link=0` and `video=0`. A picture with its lines on time (even a weak one down to -86 dB in the
bench tests) has `link=1`, and the timer resets as soon as a status second shows it; the timer starts only after
the picture's own two seconds of `video` hysteresis, and a further 2 s confirmation lets a returning picture cancel
before anything stops. A retune, a new service start, a search, the channel list or a held radio (`state` not
`viewing`) resets it too; the recorded no-signal session had `link=0 video=0` continuously with noise 15-19 %,
sync 0 and no line syncs. A signal too weak for the decoder to lock at all looks like noise and counts as no signal.

What happens:
- the preload writes `analog.idle` and sends `set-mode digital` to the service; the service stops `analog_view`
  (screen lease, decoder, scaler and pacer), restores DJI's radio firmware and the 2.4 GHz module, and exits;
- the stock UI releases DJI's idle manager and Home shows `Idle` after a confirmed return;
- it never runs while a recording is active, a take is converting, a local hold is active
  (`state=holding`), or an O4 aircraft is armed; conversion waits while idle;
- select Analog again to wake it. An unrelated keypress, restarting the UI or power cycling never retunes it.

Host-tested only so far (`idle.test.ts`, `entry.test.ts`); not yet validated on the goggles. See
[docs/safety.md](../../docs/safety.md).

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
the original pixels.

### Gain

The hook looks at each frame (0.26 ms with all four antennas, else 0.53) and writes the gain register of the radio chips itself
([view/fastgain.h](view/fastgain.h)): 6 or 12 dB down as soon as samples come within 2.5 dB of full scale, 2 to 4 dB up
every 2 ms once the signal has been low for 16 ms, which is longer than most fades. It does so whatever `antennas` is. The
external amplifiers stay on, as switching them takes a new receive window. The hook reports the gain in each frame's header.

If it finds a window it cannot work in, or a chip does not answer, it leaves the gain alone, and within half a second the
goggles choose it ([view/gain.h](view/gain.h)), as they always did before: from the levels of the last second, with a new
window for each change. Samples that clip were then cut after 30 to 200 ms, a change cost a few lines, and at 20 MHz one in
500 to 1000 stalled the radio.

With one or two antennas received, one that clips counts too, although it is not the one chosen: it would otherwise stay shut
out at the gain a weaker one needs.

Measured on the goggles on 2026-12-12, on the desk:

- A transmitter switched on next to them, all four antennas at 20 MHz, twice each: the samples clipped for 2 ms, with the
  goggles choosing the gain for 51 and 202 ms.
- The gain thrown up by about 25 dB behind the hook's back, four times a second, in each `antennas` setting at 10 and 20 MHz: the
  samples were loud for 0.8 to 1.7 ms on average, 2.1 at most. No restart of the radio; no sample lost, except 0.03 % with
  all four at 20 MHz.
- A chip made to seem dead: the goggles took over within half a second, at 10 and 20 MHz.
- In flight, all four antennas at 20 MHz, about 9 minutes with a signal from -22 to -90 dB: some 5800 changes, no restart of
  the radio, at most 0.04 % of the samples lost in 10 s; the goggles never had to take over.
- O4 after it, without a restart of the goggles: the aircraft linked, and analog came back (tried once).

Not tried: several transmitters on the air (with the amplifiers always on, a strong one nearby may disturb more).

## Limits

- At 10 MHz the sharpest edges, those of the OSD, get a faint echo.
- A change of gain costs no picture. Only while the goggles choose the gain (the fallback) and at 20 MHz, about one change in
  500 to 1000 stalls the radio, which restarts: a few seconds without a picture.
- The picture starts about a second after a channel change, up to about 10 s when the radio has to start first. The first
  picture after that takes some 0.3 s more: changes of bandwidth, receivers and antenna modes count from the second receive
  window on, and the hook waits for it. Before 2026-12-12 it did not, and a first picture could run on two antennas only.
- PAL is tested with synthetic signals only.
- From the camera to the eye it takes about 27 ms, about 6 ms more than a Skyzone 04X Pro with the same camera (NTSC; filmed
  at 240 fps).
- Three to four seconds after a picture begins the panel blinks, sometimes a few times: it is set to the camera's rate.

## How it works

**The radio.** The goggles' O4 radio is a chip of its own (Sparrow2) with several cores, loaded by a DJI service at
every boot. Radio Manager restarts it the way that service does and adds a small program, the receive hook
([hook/hook.c](../radiomanager/hook/hook.c)), to free RAM of its application core. O4's search for an aircraft then runs as always;
the hook has it listen on our channel, holds it there and sends the samples' phase over a USB channel the firmware
leaves unused, 15.36 million a second. One table in the radio's RAM is changed so that the search accepts all analog
channels. The search is moved off O4's channels before it starts, or the radio would link with an O4 aircraft that is on.
The radio always gets the O4 Air Unit Pro's images with a blank pairing, whatever aircraft was chosen last (DJI keeps a
set and a pairing per aircraft type), and DJI's service stays off while analog is on: it would write the radio's
pairing back over the chosen aircraft's. Leaving analog starts the radio and the service as DJI does.

**The antennas.** The search listens with all four receivers at once, and each has a power meter. The hook looks at them
every millisecond and picks the strongest one that does not clip ([view/antenna.h](view/antenna.h)). A change takes effect at a
millisecond's boundary; the samples before and after it are joined in phase, so it does not show. With two antennas
combined the hook sends the phase of the best one and of the strongest other one, and the goggles add them
([view/pair.c](view/pair.c)): the second is turned onto the first by their mean phase difference, and each weighed by its
phase noise. A pair stays at least 40 ms. Two antennas share the radio's buffer cleanly only in the same path mode, which
the radio's start-up calibration sets per antenna (the whole part of a delay of about 4 samples); the hook moves every
antenna to the same mode, with its filter shifted to keep the delay, before it combines.

With all four (the default) the radio's dump engine itself writes 8-bit I/Q of all four antennas into the bytes a pair
of 16-bit ones takes (it does so for a mask of three or four antennas). When `cp_offload` is on (default), Radio Manager
also loads a volatile companion image ([hook/cp_hook.c](../radiomanager/hook/cp_hook.c)) into free ITCM of the radio's idle 624 MHz CP
Cortex-M7 core (after verifying the stock FreeRTOS Idle instruction word). CP computes the 4-antenna MRC weights and DC
bias and combines in a Thumb-2 DSP loop ([hook/cp_mrc4.h](../radiomanager/hook/cp_mrc4.h)). It sends the combined I/Q, 8 bits each, and not
its phase: `channel_filter` only helps before the phase is taken, and its 7 taps fit on the goggles but not in the CP's
budget. A weak signal is a step or two of those 8 bits, so the sum is sent up to 8 times finer, by the last frame's peak
(`cp_up`): whole steps would cost it 1 to 2 dB (simulated). The frames (`IQP_FMT_IQ8_MRC4`: the four antennas' powers,
then 2 bytes a sample) go out as soon as the CP is done with them. They are double-buffered: when the AP is behind, it
sends one while the CP works on the next. Measured on a G3 at 20 MHz, all four antennas (budget 40.6 cycles a sample):

| | `cp_offload` off | on |
|---|---|---|
| radio, cycles a sample | 30.9, then 5.8 for USB | 30.1, then 6.1 for USB |
| from a frame's last sample to its last byte on USB | 0.28 ms | 0.46 ms |
| samples lost | 0.02 to 0.09 % | 0 % |
| goggles idle, with a picture | 15 % | 33 % |
| USB | 123 MB/s | 31 MB/s |

With `cp_offload` off, or when the CP hook is unavailable or times out, the AP hook passes `IQ8X4` on and the goggles
combine all four antennas on Linux NEON ([view/mrc4.c](view/mrc4.c)).
The 8-bit rounding is about 16 times coarser than the 16-bit samples', so the gain goes up to +35 dB instead of +20 in this mode.

**The headband's antennas.** The goggles have six antennas for the radio's four receivers. The crossed pair in the middle
has two of its own; the left and the right receiver each have a switch between a fold-out antenna and one in the headband.
DJI's firmware picks among them for O4, on reference signals of the aircraft. For analog it names the fold-outs, so until
now the headband's were never in use. Both switches are pins of the radio (0x5200c818, bits 0 and 1), and a switch goes over
in about 1 us without losing a sample.

With `cp_offload` the hook looks at the antenna not in use inside the vertical blanking, the left side in one field and
the right in the next ([view/headband.h](view/headband.h)): 50 us of samples, counted only as far as they have the
transmitter in common with another receiver, so that a noisy antenna does not pass for a good one. What decides is the
sum of all four receivers, averaged over 8 looks (a quarter of a second; at first from the 4th on): from 5 % more on,
the antennas change places, also in the blanking. The combining leaves its weights alone during a look and takes fresh
ones after a change. The goggles tell the radio with each request where the fields are. With no picture for a second
there is nothing to spoil, and the looks go on at any time. With `sync_flywheel` off, or a picture it has not locked
onto for a second, the fold-outs are in use. Simulated with fading at 10 m/s and antennas 6 dB apart: 1.2 to 1.3 dB more
in the weakest tenth of the time. In flight (2026-12-14, some 8 minutes) it was 0.14 dB on average: the fold-outs were
mostly the better ones. The headband's help where a fold-out is covered, folded or badly turned. radio.log has a line
every 10 s: the share of the looks with the headband's antenna in use (left/right), looks a second, changes, and the sum
in dB against the same looks with the fold-outs.

**The picture.** `analog_view` ([view/view.c](view/view.c) has the map of its threads) takes out the receiver's DC offset,
demodulates, decodes line by line and scales every line as it comes in. It is shown on the video plane below the stock UI.
A single-sample spike in the demodulated video, which is what a click of the receiver is, is replaced by the mean of its two
neighbours (and only if it lies outside their range by more than 1.3 rad: edges are left as they are).

**The panel.** The lines are written into the picture that is on the panel, 1 ms before it draws them, instead of
collecting a field first. For that the panel has to run exactly as fast as the camera: its timing is set once per picture,
to the camera's field rate (NTSC 59.94 Hz, PAL 50 Hz) within 20 millionths, and from then on its pixel clock follows the
camera: the fraction of the PLL it comes from is moved by a few millionths, so that the lines stay that far ahead for the
whole flight ([view/pace.h](view/pace.h), [view/trim.c](view/trim.c)). About one field in several thousand has a strip of rows
that comes too late for that and is shown one refresh later. Where the PLL is not the one known, the timing alone is set,
within a few millionths, and the lines are 1 to 6 ms ahead. Every field goes to the panel this way, also in noise: only the
pacer's measurements wait for a clear picture. Before the timing is set, and if setting it fails three times, whole fields are
shown instead.

**The service.** `analog_view serve` owns the radio from the moment it leaves O4 until it is back there. It runs the
picture or a search as a child process; one that dies or hangs is started again, the second time with a freshly loaded
radio. After four failures or on exit it requests a guarded return to stock.

**The radio for another mod.** See "The radio lease" below: while another mod holds the radio, the service only owns
it and puts it back; nothing of analog's own runs.

**The stock UI.** The preload adds the ANALOG row (below), hides what belongs to O4, and routes the Record button to
the selected recorder. After boot the recorder can still be listening to the wireless feed. In analog that leaves the
timer at `00:00` and creates no file. The worker switches the idle recorder to the display's write-back and
checks the source before accepting a start. If it changed the source, it restores the wireless feed once analog
ends and the recorder is idle. During either switch, a press to start recording is ignored until the source
is confirmed. Press Record again once the switch finishes. Stops still work. If the worker cannot observe the
recorder, DJI keeps control of the source. The saved OSD setting stays as it was.

**A question of DJI's, asked once.** While O4's background recorder is idle, DJI's UI keeps asking the media service for
the last background clip, and the service decodes part of every stored clip each time. In analog that went on for the whole
flight. The preload keeps the first answer while analog runs ([clip_poll.c](clip_poll.c)); measured on the bench with eight
clips stored: the four cores' idle 15.5 % -> 23 %.

A weak burst can still carry reliable colour: the decoder checks whether its phase agrees across lines (PAL: every second line).

**A weak picture gets less bandwidth.** FM noise grows with frequency, so at full bandwidth a weak picture is mostly grain
and colour confetti. The decoder measures the noise on every sync pulse; once a field's median passes about CNR 16 the
detail lift after the line comb turns into a gentle low-pass, colour is smoothed across and down the lines and faint
colour (noise on grey) is taken out, more as the noise grows. NTSC colour then switches on and off from the burst averaged
over lines instead of line by line, which removes grey bands. A strong picture is decoded bit for bit as before. The cost
is softer detail, paler and slightly spread colour on small things, and a few lines of colour shift downwards, all only on
a weak link. Measured offline on flight footage through a simulated link and on captures at the edge of range: luma error
-2 to -5 dB, colour noise -5 to -12 dB from CNR 12 down to 2; not yet in flight, not with a PAL camera, not at the
10 MHz bandwidth. `weak_picture` off keeps the full bandwidth at any noise.

## Files

In the mod's data folder (`path.analog_dir` in [contract.json](contract.json), generated into
`gen/tg_analog_contract.h`):

| File | Who writes | What |
|---|---|---|
| `analog.cmd` | UI, channel list, a holding mod | appended commands: `set-mode analog band R ch 5 freq 5806`, `set-mode digital`, `search [live] all\|common [id]`, `hold freq 5695 bw 10\|20 holder <mod id>` (further words ignored) |
| `analog.conf` | UI, channel list, service | `key=value`, atomic: `mode`, the remembered channel, `scan_bands` (1: a first search only of the common bands) |
| `analog.status` | service, picture, hold | `state`, `link`, `video`, `noise`, `sync`, `lines` (% of lines whose sync came on time; from 50 there is a `link`, and after two seconds `video`, also where the transmitter measures as noisy), `signal_db`, `channel`, `freq_mhz`, `standard`, `hud_battery`, `recording_s` (negative when not recording fields); a hold: `state=holding`, `link`, `holder`, `freq_mhz`, `bw_mhz`, `gain`, `signal_db`, `ant`, and for a moment `refused=<command>` |
| `levels` | hold | FIFO of 48-byte `ANL1` records, one per millisecond while held (`view/hold_levels.h`): magic, seq, `t_mono_us`, `p[4]` mean per-antenna power (16-bit sample squared), `gain` dB, `mhz`, flags (1 CP prelude, 2 raw fallback), `bw`, version 1. Non-blocking on both ends; full pipe records are dropped, no flash content writes. Left in place for the next hold |
| `scan-results.txt` | search | `band ch freq nf level est_dbm hit` |
| `radio-clock` | picture | how far the radio's clock is off the goggles', in ppm |
| `radio` | service | the boot in which the radio is ours, or `unverified` from the start of restoration until the manager confirms local stock state |
| `analog-enter`, `menu.cmd`, `analog-leave` | the preload | a press in Select Aircraft, on its way to the entry worker |
| `service.lock`, `list.lock` | service; list, playback | one service; the picture pauses while the second one is held |
| `flying` | the preload | there while an O4 aircraft is armed: the list and the service leave the radio alone |
| `analog.idle` | the preload | there while analog is idle after the no-signal timeout: the radio is back with DJI's firmware and the picture is stopped; removed on wake, on leaving analog or by the next UI if the conf is not analog |
| `files.lock` | whoever changes `analog.cmd` or `analog.conf` | held for the change ([files_lock.h](files_lock.h)) |
| `hold.lock` | a holding mod | the radio lease (below) |

In the mod's run folder (`run/analog/`):

| File | Who writes | What |
|---|---|---|
| `status` | the preload's entry worker | Home's row, card, LIVE line and pill ([docs/mods.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md), Home): off (grey, the remembered channel), starting or searching (amber), a search done, the list open or a hold (blue: `Held`, `foxhunt · 5695 · 10`), a picture (green: channel, standard, signal), no video (amber), the service gave up (red) |
| `service.log` | service and its children | what they print, emptied at 256 KiB; the console's Logs shows it as Analog |
| `radio.guard` | preload | atomic 0600 file, one decimal line `grant sampled safe\n`. `sampled` is the original CLOCK_BOOTTIME timestamp in ms, not the write time. `safe` is 1 only for a fresh disconnected, disarmed sample and a quiet recorder. Replaced every coordination cycle while Analog owns the foreground, including release and recovery. Cleared on restart or loss of foreground. Missing, mismatched, stale, future or unsafe samples and the separate `flying` marker veto resets. |

Live Spectrum snapshots travel over a RAM-only abstract-namespace `AF_UNIX` `SOCK_DGRAM` socket bound by `channels` (no files written in `run/analog/` during continuous sweeps).

## The legacy local radio lease

This interface does not select Analog or transfer ownership. It can only operate inside an existing
Analog foreground grant. It is not the inter-app handoff protocol.

The interface for a mod that wants the goggles' radio on a channel while it runs, with analog's own picture and behaviour
out of the way. Fox Hunt uses its own grant and does not use this interface. All files are in `analog_dir`; their names
and the hold timings are in [contract.json](contract.json) (`file.analog_*`, `limit.analog_hold_*`, generated into
`gen/tg_analog_contract.h`). A mod that talks to Analog FPV copies those few values into its own `contract.json` and
pins `requires.analog`.

1. Check `flying`: while it exists an O4 aircraft is armed and the service refuses (it checks again itself).
2. Open `hold.lock` (create it if missing) and take `flock(LOCK_EX)`; retry for a moment, the service only looks.
3. Append one whole line to `analog.cmd` under `files.lock`, as [files_lock.h](files_lock.h) `cmd_append` does:
   `hold freq <5470..5969> bw <10|20> holder <mod id>` (the id `[a-z0-9._-]`, 31 at most). The preload's worker starts
   the service if none runs. Another `hold` line retunes (about a second; no reload), except
   from 20 to 10 MHz: after a 20 MHz stream the radio is loaded again first (as for a 10 MHz picture or a search).
4. Touch `hold.lock` (`futimens`) at least every `analog_hold_touch_s`; untouched for `analog_hold_stale_s` (10 s)
   counts as a hung holder.
5. Read `analog.status`: `starting` while the radio loads (about 10 s from O4), then `state=holding` with your `holder`,
   `freq_mhz`, `bw_mhz`, `gain`, `signal_db`, `ant`. `failed` is not evidence of return to O4. Anything else, or
   another holder: the lease ended. While holding, read the four-antenna levels from the `levels` FIFO: open read-only,
   non-blocking, parse the 48-byte `ANL1` records (`view/hold_levels.h`); `p[4]` is the CP's mean per-antenna power in
   16-bit sample-squared units (`mean(I^2 + Q^2) * 256`) and `gain` the samples' receive gain in dB. An open without a
   writer or a full pipe is harmless; records carry a monotonic timestamp and sequence number.
6. Close `hold.lock` to give the radio back. There is no release command: leaving, crashing and being killed are the
   same way out, and a hang ends by step 4.

What the service does meanwhile ([view/service.c](view/service.c)):

- It runs `analog_view hold` ([view/hold.c](view/hold.c)): all four antennas combined through the CP offload's MRC
  prelude (`IQP_F_FOUR | IQP_F_CP_OFFLOAD`; raw IQ8X4 fallback without the CP), gain followed as in the picture and the
  samples dropped; a record per millisecond to the `levels` FIFO beside `analog.status`. No screen, decoder, recorder or
  pacing thread. It needs no screen, so DJI's camera view is not touched.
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

Each pointer must hold what the dynamic linker bound it to, or nothing is replaced. Another mod may wrap these
functions (`aircraft_list` wraps `At` to leave rows out); the replacements then call through its wrapper, and the
ANALOG row stays after DJI's rows, with a copy of the first aircraft tile that is listed.

## Safety

- **The mod only receives.** The hook has no command to transmit and refuses writes to the transmitter's registers.
  Whether DJI's firmware sends anything by itself while it searches for an aircraft was not measured.
- **Analog asks Radio Manager to quiet the 2.4 GHz link** ([view/gfsk.c](../radiomanager/view/gfsk.c)). It is a module of its own that
  hops over its channels without a remote too. Its DJI service is stopped and the chip held in reset; leaving analog starts
  the service, which sets the module up again. After a killed service the next one does; if the modded UI is gone as well,
  a power cycle does. In the first minute after the goggles' start it stays on, as DJI's updater asks it for its version
  then. If a stream starts in that minute, quieting waits for the next worker start, never interrupting
  an active stream or take. While quiet a remote has no link over it and cannot be paired. Goggles in ham mode have the country's 2.4 GHz channels
  after analog until an O4 aircraft links.
- **Recovery requires confirmation.** Service death and a power cycle do not clear the journal.
- **DJI's radio firmware stays as it is.** The hook is only ever in the radio's RAM and is loaded anew each time analog
  starts. A remembered channel is not permission to start.
- **Known firmware only.** The UI's build number, every pointer that is replaced, and the radio firmware's words that
  are about to change are compared first. If one differs, it is left alone.
- **The panel gets its timing back.** Analog changes its blanking only, for 59.94 or 50 Hz, with DJI's own calls, and goes back to
  the mode it found when the picture ends. A timing of one's own must not stay: DJI's player would bring the panel to a standstill after a
  video. After a crash it stays until the picture begins and ends again, or a power cycle.
- **The panel's clock gets its rate back.** While a picture is shown, the fraction of the PLL behind the panel's pixel clock
  is written directly, by at most 100 millionths: the kernel has no call for it and never changes it after boot. The DSI
  link's reference, the front camera's clock and the second display path come from the same PLL and move with it. It is
  written only where the device tree names the known PLL, marks its rate as one the kernel leaves alone, and its
  registers read as its own rate, or as what a run that was killed may have left of it. While it follows, it moves by
  one millionth a refresh at most; it is put back in one step: by the picture when it ends, by the service after a
  picture that died or was killed and on every way back to digital. After a killed service it stays, within those 100
  millionths, until the next picture starts, or a power cycle; so it does where the service cannot reach it, which it says
  in its log.
- **Idle goes through the normal way out.** Idle sends `set-mode digital` to the service, which restores the radio and the 2.4 GHz module exactly as leaving analog does; it never runs during a recording, conversion, radio lease or with an O4 aircraft armed, and refuses to wake while one is armed. It never powers the goggles off.
- No writes to `/system`, `/vendor` or any partition.

## Build and test

```sh
# from the platform checkout:
./tg dev build
npx tsx --test mods/analog/test/*.test.ts      # rows, list, entry, service, picture, panel, antennas, gain
```

Direct `analog_view load`, `stock`, `-f`, `scan` and `hold` are refused. Conversion and file replay do not take a radio lease.

## Reception HUD

Antennas with their bars, channel, signal level and goggles battery (`view/hud.c`, drawn by `view/g3_analog_hud.h`).
core.display shows it as its overlay card, so it takes no button and hides under DJI's menus, dialogs and the quick bar;
DJI's recorder records the UI, so it is in recordings. A thread of the viewer at normal priority looks five times a second,
redraws only when something shown changed and publishes only the changed pixels. It takes no lock of the picture's threads.
Settings > Analog FPV: Reception HUD (`Center`, `Right`, `Left`, `Off`), HUD position (`Top`, `Middle`, `Bottom`) and HUD
size; a change shows within a second.

- Place: `Center` (default) draws a slim single-row pill at the top, or at the bottom with `Bottom`; `Right` and `Left` sit in
  the black bar beside a 4:3 picture at Top, Middle, or Bottom, clear of the flight controller's OSD (over a 16:9 picture they
  draw a compact strip). In the right bar they keep clear of DJI's recording time and of "No video signal"; at the bottom a
  message of DJI's during a picture still covers the same place.
- Battery: the goggles' battery percentage and charging indicator are read from `dji_sys`'s blackbox log every 2 s (`--%`
  after about 14 s without a new report). DJI's own icon is hidden only while the HUD is on the screen and has a value
  (`hud_battery` in analog.status, core.display's `overlay_shown`).
- Antennas: those in use are lit. A2 and A3 become H2 and H3 while that receiver is on its antenna in the headband, and the
  icon lights that half of the band over the goggles instead of the fold-out antenna. With all four combined each has the bars of its own power; with two, both have the
  stronger one's, the only level known. 4/3/2/1 bars from -55/-65/-75/-85 dB.
- Colour: how well the picture holds, from the lines whose sync came on time in the last second: green (cyan with one
  antenna) from about 80 %, amber from about 60 %, red below and on NO SIG (`video` in analog.status, where the bars are
  hidden). Amber too when the strongest antenna has been down to one bar for about two seconds, before the picture fails.
  Not the measured noise.
- Level: `signal_db`, the frames' peak less the gain: dB, not an RSSI.
- The dump engine's mask bits 0..3 are R0 R1 A2 A3 (AnalG3N's names): R0 and R1 are the crossed pair in the middle of
  the headset, A2 the left and A3 the right of the antennas that fold out (covered by hand, 2026-12-13).

## Credits

The order does not mean roles; everyone here made the mod better.

- [MacieGx](https://github.com/MacieGx): the first version of the mod, combining the four antennas, gain control, picture sync, recording
- [yi5](https://github.com/0x796935) (0x796935): antenna combining on the radio's CP core, the reception HUD, the Native 2x picture, the click filter's threshold
- [LAP87](https://github.com/LAP87): [OpenDJI](https://github.com/LAP87/OpenDJI), where the receive hook, its loader, the sample format and the video decoder come from
- [dmitrii-galantsev](https://github.com/dmitrii-galantsev): weak NTSC colour, a faster scaler, the channel page in the console, leaving analog without DJI's dialog
- [IIIEBA](https://github.com/IIIEBA): the quick bar
- [FLORIANSV35](https://github.com/FLORIANSV35): button sounds on the quick bar, the smoothed antenna power behind the HUD's bars
- [Zuim](https://github.com/zuim): the display code, from PC Display; working together with Aircraft list; the channel list from the Status menu
- [stv0g](https://github.com/stv0g): key hints drawn as keycaps, safer file writing
- [FelipeCris](https://github.com/FelipeCris): proposed automatic colour control, PAL line averaging and the strided input in OpenDJI PR 6; written anew here

Thank you also to everyone who tested the mod, reported problems and shared ideas.

The receive hook, the sample format and the video decoder (`../radiomanager/hook/`, `view/iq_pack.h`, `view/fm_cvbs_demod.*`) and the
way to load the hook into the radio (`../radiomanager/view/load.c`) come from [OpenDJI](https://github.com/LAP87/OpenDJI) by LAP87 and
contributors, under the MIT licence ([view/LICENSE.OpenDJI](view/LICENSE.OpenDJI)). Thank you!

The click filter's threshold comes from [OpenDJI PR 15](https://github.com/LAP87/OpenDJI/pull/15) by 0x796935.

The reception HUD's renderer (`view/g3_analog_hud.h`) is from [AnalG3N](https://codeberg.org/yi5/AnalG3N) by yi5, here
under this repository's AGPL-3.0-or-later with the author's permission; its changes are listed in its header.

The display code (`view/screen.c`) is a reduced version of [PC Display](../pcdisplay)'s.
