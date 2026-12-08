# The stack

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
| glue (`users/dgalants/stack-home`) | Home rows and status files for Network and Screen Cast, which #79 lacks because it predates #76 |
| [#84](https://github.com/tinkerglass-org/tinkerglass/pull/84) (MacieGx) with `users/dgalants/stack-analog` | Analog FPV, ported to #76's launch requests, with a channel page in the console and a Home row |
| this commit | `STACK.md` and the workflow that builds the release |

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
(Chrome or Edge, WebUSB); the experimental mods show only with Developer mode on there.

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

Pull the branch, delete the old zip, download the newest one and install it again with the same command. The previous version is kept:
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
