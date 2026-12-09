# The stack

**Try it in the browser: <https://dmitrii-galantsev.github.io/tinkerglass-upstream/app/>** (nothing to install on the computer)

1. Open the link in Chrome or Edge (any Chromium browser with WebUSB; not Firefox or Safari), with the goggles
   switched on and plugged into the computer by USB-C.
2. Connect, then choose the goggles in the list.
3. Tick the mods you want (Network, Screen Cast and Analog FPV are listed unticked) and press **Try until restart**
   (nothing stays on the goggles) or **Install**.

It needs the goggles on firmware `01.00.1600`. On Windows the goggles' *BULK Interface (Interface 4)* needs the WinUSB
driver once ([Zadig](https://zadig.akeo.ie); the page's Connect help says how). The page carries the stack's own bundle,
rebuilt on every push of `stack` (its banner links the exact commit it was built from), and is unreviewed code: read [Safety](#safety) first.

This branch (`stack` in [dmitrii-galantsev/tinkerglass-upstream](https://github.com/dmitrii-galantsev/tinkerglass-upstream))
is what runs on the author's DJI Goggles 3: [tinkerglass](https://github.com/tinkerglass-org/tinkerglass)'s `main`
plus the open pull requests below, merged in this order and rebuilt whenever one of them moves.
Every push builds a bundle; the one prerelease [`stack-latest`](https://github.com/dmitrii-galantsev/tinkerglass-upstream/releases/tag/stack-latest)
always holds the newest zip and `STACK.txt` (what it was built from).

| Part | What it adds |
|---|---|
| [#77](https://github.com/tinkerglass-org/tinkerglass/pull/77) | install, retirement and rollback on `/vendor` keep a version's files while something still runs or maps them, and the installer checks more before it swaps |
| [#76](https://github.com/tinkerglass-org/tinkerglass/pull/76) | the goggles' five-key console (More → Tinkerglass) with a Home that mods declare |
| [#79](https://github.com/tinkerglass-org/tinkerglass/pull/79) | Screen Cast over USB and Wi-Fi, and the Network mod (hotspot or join) |
| glue (`users/dgalants/stack-home`) | #76 and #79 merged, with Home rows and status files for Network and Screen Cast and the Apps paths in their texts |
| [#84](https://github.com/tinkerglass-org/tinkerglass/pull/84) (MacieGx) with `users/dgalants/stack-analog` | Analog FPV, merged onto the glue (its files under `/data/tinkerglass`, its radio image in the schema 3 manifest), then our analog work: see below |
| this commit | `STACK.md` and the workflow that builds the release |

Each part is merged on `main` of [tinkerglass-org/tinkerglass](https://github.com/tinkerglass-org/tinkerglass) as it
is at the build, which since #85 keeps settings and data in `/data/tinkerglass` (see Update).

### Analog FPV in the stack

On top of MacieGx's #84, `users/dgalants/stack-analog` adds, in this order:

- the console: an Analog FPV entry in Apps, a channel page (it opens on Search again, lists only channels where the
  last search found video, All channels shows the rest), a Home row and the mod's log in Logs, and a Channels row on
  the mod's Settings page (`menu[].in_settings`);
- a click filter in the demodulator (single-sample spikes of a weak signal), fused with the phase step on Arm;
- full-rate recording: the decoded fields saved beside DJI's clip on the card, started and stopped by the stock
  Record action, exported to a constant-rate H.264 video;
- 20 MHz reception: the receive hook kept ahead of the ring, pauses counted at that rate, sample pairs averaged;
- `radio.log`, one flight's picture and radio numbers every 10 s and every break of the stream;
- the settings below;
- two antennas combined at 10 MHz (experimental);
- MacieGx's four antennas at 20 MHz and no antenna change a whole ring ahead (from his fork's branch
  `feat/analog-20mhz-4ant`, his authorship kept);
- the settings file read, and `radio.log` written, on the viewer's writing thread (`later.h`, from #84), so nothing on
  the picture's threads waits for flash.

| Setting (`./tg config analog ...`) | Default | What it does |
|---|---|---|
| `bandwidth` | 10 MHz | 20 MHz: less grain and stronger colour on a weak link; a gain change can freeze the picture for about half a second. The picture starts again within a second when it changes |
| `antennas` | Best of 4 | `2 combined` adds two antennas' signals before FM detection, at 10 MHz only; a bench experiment. At 20 MHz the radio always picks the best of all four |
| `click_filter` | on | replaces single-sample white and black dots of a weak signal; applies at once |
| `temporal_filter` | on | mixes still parts of the picture with the frame before: less grain; applies at once |
| `search_on_open` | on | the channel page searches the band by itself when the last search is old or found no video, never while a picture is on |
| `record_fields` | on | full-rate recording beside DJI's clip, about 830 MB per minute; applies to the next recording |

`git log --first-parent` on the branch shows each merge; `STACK.txt` in the release lists the same for that build.
These are unreviewed, unmerged changes and three of the mods are experimental: read [docs/safety.md](docs/safety.md) first.

## Install a prebuilt bundle

You need a Goggles 3 on firmware `01.00.1600`, a USB cable, Node.js 24 or newer, pnpm and `adb` on the PATH.
No Android NDK: the bundle is already compiled. On Windows the goggles' *BULK Interface (Interface 4)* needs the
WinUSB driver once ([Zadig](https://zadig.akeo.ie)).

```sh
git clone --branch stack https://github.com/dmitrii-galantsev/tinkerglass-upstream.git tinkerglass-stack
cd tinkerglass-stack
pnpm install
rm -f tinkerglass-*.zip            # older downloads would match the install command below too
gh release download stack-latest --repo dmitrii-galantsev/tinkerglass-upstream --pattern 'tinkerglass-*.zip' --clobber
# no gh: take the zip from https://github.com/dmitrii-galantsev/tinkerglass-upstream/releases/tag/stack-latest

./tg doctor                       # tools on this machine, and the goggles when connected
./tg adb                          # root ADB over USB (DUML), SELinux unchanged; run it again if doctor shows no ADB device
./tg install --bundle="$(ls tinkerglass-*.zip)" --mods=background,pcdisplay,sounds,network,screencast,analog
```

Use the checkout and the zip of the same moment: download the zip right after cloning or pulling, because the
installer refuses a bundle it cannot work with. The install is persistent on `/vendor`, and the session starts
and must pass its health check, or the previous state comes back. It does not start by itself at power-on:
`./tg boot on` arms that (or add `--boot-start` to the install). `--mods` lists what to install; leave it out to keep
the mods already installed. The bundle also carries `osd_fonts`, `crashtest` and `template`, which this list leaves out.

The web app takes the same zip: `./tg web --bundle="$(ls tinkerglass-*.zip)"` starts it at http://localhost:5173/app/
(Chrome or Edge, WebUSB). The page above is that app, built from the same zip on every push (the workflow `stack-release.yml`).

### Build it yourself instead

Needs the Android NDK r25 or newer (`ANDROID_NDK_HOME`, or `~/Android/Sdk/ndk/<version>`; `nix develop` has one;
[docs/dev.md](docs/dev.md)).

```sh
pnpm install
./tg adb
./tg dev build --experimental     # out/tinkerglass-<version>.zip
./tg install --bundle="$(ls out/tinkerglass-*.zip)" --mods=background,pcdisplay,sounds,network,screencast,analog
```

## Settings

```sh
./tg status                                   # what is installed and running
./tg config network mode=ap ap_psk=<8 to 63 characters>   # the hotspot (./tg help lists every key of ./tg network)
./tg network --mode=join --ssid=<name> --psk=<password>   # or join a Wi-Fi network
./tg screencast                               # watch the liveview on this PC (ffplay); --discover finds it on the network
./tg config <mod>                             # every setting of a mod
```

On the goggles, More → Tinkerglass → Apps: **Network** turns the link on and off (its Mode is in the settings),
**Screen Cast** starts the stream, **Analog FPV** searches the band and sets the channel. Analog itself is one more
aircraft in the stock menu: middle button, Status, Switch, ANALOG (see [mods/analog](mods/analog/README.md)).

## Update

Pull the branch, delete the old zip, download the newest one and install it again with the same command. Builds
before #85 kept settings and data in `/data/vendor/tinkerglass`; the first install of a newer build moves that tree to
`/data/tinkerglass` (Wi-Fi settings, analog channels and `radio.log` included) and removes the old one. The previous version is kept:
`./tg rollback` swaps back and `./tg start` runs it. The stack is force-pushed, so use
`git fetch origin && git reset --hard origin/stack` instead of `git pull` in a checkout you do not work in.

## Uninstall and stop

```sh
./tg stop                 # the stock UI comes back until the next start
./tg boot never           # the kill switch: no session at all, at power-on or by hand
./tg uninstall [--purge]  # remove tinkerglass from /vendor (--purge: settings and data too)
```

Tapping BACK repeatedly from power-on until about 25 s in starts the stock menu for that boot.

## Safety

- Experimental software, not affiliated with DJI; hardware results are for firmware `01.00.1600` only, and
  [docs/safety.md](docs/safety.md) says what is validated and what is only host-tested. It never writes `/system`.
- **Analog FPV** restarts the goggles' O4 radio with a small receive program in the radio's RAM; DJI's firmware comes
  back when you leave analog and at a power cycle. Do not switch to ANALOG, search or change channels while an O4
  aircraft is connected and armed (the mod refuses). It has no command to transmit.
- **Network** runs a Wi-Fi hotspot whose default name and password are both `tinkerglass`: change `ap_psk` before turning
  it on. It refuses while DJI's own Wi-Fi is on.
- **Screen Cast** over the network has no password and no encryption: anyone on that network can watch. Use it on a
  network you trust, or over USB.
- #77 and #76 change install, rollback and boot code. docs/safety.md marks each of those paths as validated on
  hardware or only host-tested; read it before relying on `./tg rollback`.
