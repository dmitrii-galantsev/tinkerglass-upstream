# Network

The goggles on a network, for other mods: [Screen Cast](../screencast/README.md) streams over it.
Mods ask this one for a link instead of running radio code themselves.

Two modes, `hotspot` and `join`, shown on the goggles and in the app as **Hotspot** and **Join**
(settings, the CLI, the state file and `network up hotspot|join` use the lower-case values).

- **hotspot** (the default): the goggles host a WPA2 hotspot `ap_ssid` (default `tinkerglass`, password `ap_psk`, default
  `tinkerglass`) on 2.4 GHz (the least disturbed channel) by default, or 5 GHz channel 36 when **5 GHz hotspot** is on;
  address `192.168.4.1/24`, DHCP 192.168.4.50 to .150 from
  dnsmasq. With the welcome page off no gateway is handed out, so a PC keeps its own internet route.
  With the welcome page on (off by default) the lease names the goggles as router and DNS: iOS runs its
  captive check only when DHCP gives a gateway, and `network_portal` answers only the system
  connectivity-check names and refuses everything else at once, so other resolvers still work.
- **join**, Join: the goggles join the Wi-Fi network `ssid` (2.4 GHz by default, kept to `band`) with `psk`
  (empty: open) and take an address by DHCP (busybox udhcpc, no default route is added).
- **DJI's Wi-Fi comes first**: `dji_network` owns the radio while the goggles' own Wi-Fi is on.
  While a hostapd or wpa_supplicant not ours runs, `up` refuses with its pid and touches nothing.
  It stops only the processes it started (pidfiles in its run directory) and leaves the driver
  loaded. The check runs once, before the radio is touched: DJI's Wi-Fi turned on while a bring-up
  is under way, or while the link is up, is not refused (there is no lock both sides take); its
  daemons are never signalled, and `down` leaves the interface alone while they run.
- **Security**: the default hotspot password is public; change `ap_psk` (8 to 63 ASCII characters).
  Names and passwords with quotes, backslashes or control characters are refused rather than
  escaped. Unreadable or oversized settings do not start a link. If the saved settings disappear
  while connected, the link stops instead of switching to the default hotspot.

## Settings (`tg network`, the app's Network panel, the goggles' Network page)

On the goggles, More → tinkerglass → Mods → Network starts with the switch and Sync clock, then the link's status, then the
settings. Names, passwords and the country are set in the web app or with `tg network` (the goggles have no
keyboard): the page lists the ones the mode uses under "Set in the web app", a password only as set, not set or
the default.

| Key | Default | |
|---|---|---|
| `mode` | `hotspot` | which link the Network switch and a plain `network up` bring up: `hotspot` or `join`. It does not turn anything on or off: the switch does (below) |
| `ssid` | empty | `join` only: the network to join, 1 to 32 bytes, no quotes, backslashes or control characters |
| `psk` | empty | `join` only, a secret setting: empty (open) or 8 to 63 printable ASCII characters, same exclusions |
| `ap_ssid` | `tinkerglass` | `hotspot` only: the hotspot's name, same rules as `ssid` |
| `ap_psk` | `tinkerglass` | `hotspot` only: the hotspot's password, same rules as `psk`. Not secret: the goggles' Network page shows it, for typing it on a phone |
| `hotspot_5g` | off | `hotspot` only: turn on to use 5 GHz. A stored `channel_5g` alone does not turn it on |
| `channel` | `0` | 2.4 GHz hotspot channel, 1 to 13. `0`: automatic, below |
| `channel_5g` | `36` | 5 GHz hotspot channel: `36`, `40`, `44`, `48` |
| `band` | `24` | join scanning and association only: `both`, `5low`, `5`, `24` (below) |
| `country` | `US` | 5 GHz hotspot country; a saved ISO country code wins, empty uses the default |
| `portal` | off | the welcome page: port 80 on the link's address answers (`/`, `/api/services`, `/release`, `/gui` and `/control`), and in hotspot mode DNS for the OS connectivity probes. Off: exactly the link without it, no DNS option, nothing on 53 or 80 |
| `control_pin` | `0000` | `portal` only: 4-digit PIN for the goggle GUI (`limits.settings_pin_digits`). Type `pin`: shown as `****` on the goggles, edited there with a keypad (OK on the row), hidden by `tg config` unless `--show-secrets`. Default is public: change it on a shared network |
| `clock_sync` | off | Sync clock on connect: one clock sync each time the link comes up ([Clock](#clock)) |
| `ntp_server` | `pool.ntp.org` | the NTP server Sync clock asks: a host name or IPv4 address, 1 to 127 characters |
| `hostname` | `auto` | the mDNS name, `<hostname>.local` ([mDNS](#mdns)): `auto` (also a missing or malformed value) is `tinkerglass-<id>`, a saved id or else the last four hex digits of the Wi-Fi MAC; otherwise 1 to 63 letters, digits or hyphens, none at either end; empty announces nothing. Applies live, to the mDNS switch only. `tg network` does not take `--hostname`: set it with `tg config network hostname=<name>` or in the web panel |

They apply at once: while a link is up, its holder sees a change of the mode or of the settings that
mode uses, takes the link down and runs `up` again; a link that is down
uses them when it next comes up. `tg network` and the panel check each value as the program
does ([web/settings.ts](web/settings.ts)) and refuse a bad one. `tg config network` hides
the join password unless `--show-secrets`, and the goggles show it only as set or not set; that masks it only: `config/network.conf` holds both passwords in plain
text, readable by any process on the goggles. Set the country in the web panel or with `tg network`.

For compatibility, `tg network --channel_5g=off` turns 5 GHz off and a numbered `--channel_5g`
turns it on. To save a new channel without using it, pass `--hotspot_5g=off` too. The goggles'
separate channel picker never changes the toggle.

```sh
tg network                                        # show (the password only with --show-psk)
tg network --mode=hotspot --ap_psk='a long passphrase' --hotspot_5g=off --channel=11
tg network --mode=hotspot --channel_5g=36 --country=DE
tg network --mode=join --ssid=home --psk='example-passphrase'   # --psk= for an open network
tg network --portal=on --control_pin=4821         # welcome page and PIN-guarded GUI on port 80
tg dev open network                               # the switch: starts the link, or stops it when it is up
```

### Automatic channel

With `channel` at `0` each start of the hotspot scans once (0.6 s, measured) and takes the channel from 1 to 11 with the
lowest cost; 12 and 13 are not allowed everywhere, so only a set channel uses them. The log line names the channel, every
cost and whether the scan worked. A running hotspot is never moved.

- **On the same channel** as another network the two take turns: that costs little.
- **1 to 3 channels beside it** neither hears the other's frames and both lose them: that costs 3 to 1 times as much, the
  nearest most. A stronger network costs more; one weaker than -85 dBm costs nothing.
- **The second half** of a 40 MHz network is used only now and then and counts a quarter. Below and above a primary channel
  the strongest one counts, whichever network it belongs to.
- **DJI's 2.4 GHz module** for its remotes shows in no scan. It hops at 2460 to 2472 MHz, with or without a remote, and
  beside it 4 of 16 first joins on 11 failed. While its service runs it counts as a strong network on 12; Analog and Quality of
  Life (`rfkill_2g4_gfsk`) put it to sleep, and then 11 is as good as any.

The rule was measured in one room with one strong network, on 1 to 11. It sees Wi-Fi only: not a drone's link, Bluetooth
or a microwave oven.

### One switch

Whether the link runs is one thing: the switch at the top of More → tinkerglass → Mods → Network (`network toggle`, or `network up` and
`network down`; the state file says which). `mode` only picks which link a press brings up, so a
press starts the last mode saved in settings, from the web panel, or with `tg network` or `tg config network`.
A refused press keeps it. A one-shot `network up hotspot|join` runs that mode without changing the saved choice.
A fresh install uses `hotspot`. Change the public hotspot password before switching it on. The flow for a
network cast is Network on, then Screen Cast: Screen Cast streams over the link while it is up and
uses USB otherwise; it never starts one.

**From 0.2.0**: `off` is not a mode any more (a stored `mode=off`, or any unknown value, reads as the hotspot, and
`tg network --mode=off` and `tg config network mode=off` are refused: stop the link with the switch), and the band `auto` is called `both`
(`band=auto` in a stored file or on the command line still reads as `both`). `network up` without a mode
brings up the configured one and no longer exits 3 for `off`.

The hotspot was stored as `ap` before it was named `hotspot`: a stored `mode=ap` reads as the hotspot,
which is the default anyway; `--mode=ap` and `network up ap` are refused.

### Band

A DJI O3 air unit sends its video to the goggles on 5725 to 5850 MHz and listens for them on 2.4
and 5.8 GHz (DJI's O3 specifications); the goggles' Wi-Fi radio sits in the same housing as their
receiver. 5 GHz Wi-Fi in the goggles was seen to disturb DJI drones' links and the analog picture,
so both modes default to 2.4 GHz, and Home, the panel, the settings' help and `band_warning` warn
while 5 GHz is selected. 2.4 GHz is a DJI band too; nothing warns about it.

A 5 GHz choice saved before 2.4 GHz became the default (`hotspot_5g` on, a `band` other than `24`)
is set back to 2.4 GHz once, by the first `up` after the update, which logs it. A choice saved after
the update but before that `up` is set back with it; one made later stays.

`band` limits where a join can scan and associate:

| `band` | Channels | |
|---|---|---|
| `both` | any | 2.4 and 5 GHz, the driver's choice |
| `5low` | 36 to 48 (5180 to 5240 MHz) | the hotspot's `channel_5g` choices are the same channels, but a join has no channel to choose, so this stays a band |
| `5` | 36 to 64, 100 to 140 | every 5 GHz channel whose 20 MHz stays below 5725 MHz |
| `24` | 1 to 13 | 2.4 GHz only, the default |

- **join**: wpa_supplicant scans and joins only on the band's channels (`freq_list`, `scan_freq`)
  and never scans in the background (`bgscan=""`). When the network is not found in time, one
  passive scan of every channel (it listens, it does not transmit) tells whether it is there outside
  the band, and the error names those channels. Associated outside the band (the driver chose) is a
  failure, and so is a wider channel that reaches 5725 MHz around an allowed primary (80 MHz on
  channel 140 spans 5650 to 5730 MHz). The check uses `wpa_cli signal_poll`'s `WIDTH` and both
  centre frequencies. Without a width, an off-primary centre implies at least 80 MHz; a second
  centre implies 80+80 MHz. Without either hint only the primary's 20 MHz can be checked. When
  the firmware roams outside the band the holder takes the link down.
- **5 GHz hotspot**: with no override, hostapd uses `US` (`wifi.fallback_country` in
  `contract.json`). US/channel 36 is a known working combination on these goggles,
  **not a worldwide regulatory domain**. There is no country detection or setup step. The CLI
  and panel show the configured country; `network status --json` reports the live link's `country`.
- **Local rules:** channels 36 to 48 are low-power, indoor-only in some regions. You are responsible
  for using the correct country and complying with local power and outdoor-use rules. Set the actual
  country with `tg network --country=CC` or in the web panel, or turn **5 GHz hotspot** off.
- `status --json` and `signal` report `band_setting`, `allowed_mhz` (`null` for `both`), where the
  radio is (`band` `2.4|5|6`, `channel`, `freq_mhz`) and `band_warning` while it is on
  5 GHz. The hotspot uses 20 MHz (`ieee80211n` without HT40).

## The program: `mods/network/bin/network`

```
network up [hotspot|join]         bring the link up (the configured mode, or the one named) and wait for the address
network down                      take it down, whoever brought it up
network down --holder=PID:START   take it down only if that holder (as `up` printed it) still holds it
network status [--json]
network signal [--json] [--peer IP]   the link's signal strength, as JSON
network toggle                    the menu entry: down when up, else up
network clock [--auto] [--id=ID]  Sync clock: set the goggles' clock from ntp_server (below, Clock)
```

Run it with the environment of a mod's program (`TG_RUN_DIR` = `$TG_RUN_ROOT/network`,
`TG_CONFIG_FILE` = the absolute `TG_PATH_CONFIG "/network.conf"`, as the menu passes it); a program of
another mod sets these two for the child.

`up` is idempotent: when the link is already up it changes nothing and prints the state with
`changed=0` (a different requested mode fails: `network down` first). A caller behind another
`up` shares its result: if that attempt fails, the caller fails rather than starting a second
cold join. Behind a `down` it waits, then makes one attempt. Budget `network.up_ms` (90 s in
`contract/device.json`) for that wait and one cold join (driver load, interface, association
and DHCP). On success the interface has an address and one process named `network` stays behind,
the **holder**, whose pid and start time are in the state file. The holder takes the link down on
SIGTERM (`network down`, or `tgd` stopping the session, which stops every program of the install
area), when hostapd (and dnsmasq for `hotspot`) or wpa_supplicant is gone, when a joined network
moves outside `band`, or when the settings it came up with change (it reads them every
`network.hold_poll_ms`; a mode named on `up`'s command line is not a change). Before it does, it marks
the state `stopping`, and an `up` meanwhile waits for the teardown and brings the link up again.
After a settings change the holder reserves `starting` for its
child under the state lock. The child runs `network up [mode] --restart` (internal), only while
that reservation still names it. A concurrent `down` cancels the restart; an old `down --holder`
cannot take down the new holder. SIGTERM during bring-up undoes whatever the starter acquired.

`down --holder=PID:START` checks the holder under the same lock `up` and `down` take: when the
link is held by exactly that process (pid and start time), it is taken down and stdout is
`changed=1`; otherwise nothing changes, stdout is `changed=0` and stderr says why (exit 0 both).
A `down` cancelled while waiting for the state lock returns 1 without changing the link.

Exit status: `0` done; `1` failed (the reason on stderr, lines starting `network: `); `2` usage. The same lines go to
`$TG_RUN_DIR/network.log` (the earlier run in `network.log.1`).

Stdout of `up` and `status` is the state without internal starter identity, plus one line: `changed=0|1` for `up`,
`configured=hotspot|join` for `status`. `status --json` prints one object with the same fields but
`start` (`pid` and `since` as numbers, `null` when down) and the band fields above. The password is
never printed or stored in the state.

`signal` always prints one JSON object (`--json` is accepted and changes nothing): `link`, `mode`,
the band fields, `rssi_dbm`, `link_mbps` and `signal_error`. A joined link reads `wpa_cli
signal_poll` (`AVG_RSSI` first). A hotspot reads `hostapd_cli all_sta`: with `--peer IP` the
station that has that address in the ARP table (the viewer), else the weakest station, never an
average. Without a reading there it falls back to `/proc/net/wireless`. On fw 01.00.1600 the
driver gives hostapd no `signal=` per station and `/proc/net/wireless` has no row in AP mode, so a
hotspot answers `rssi_dbm: null` with `signal_error: "no signal reading"`. The link down is an
answer (`signal_error: "the link is down"`, exit 0), not a failure. A hotspot whose `hostapd_cli
status` gives no `freq` reports the channel of the `hostapd.conf` it was started with, not the
settings (the holder brings it up again with those within a second).

### Captive portal (`portal=on`; off by default)

`mods/network/bin/network_portal` is started as the fourth recorded daemon, on the link's address
only: `up` starts it before dnsmasq (hotspot) or after the lease (join), and `down` stops it with the
other daemons. It binds its sockets, forks into the background and the starter's command returns
(the exit status is the answer: 1 when a socket it needs cannot be bound, with the reason on stderr).
The network program writes `network_portal.conf` in the run directory: `address=`, `mode=`, `port=`,
`dns=` the UDP port or 0, `run=` the run root the registrations and control requests are read from,
and `config=` the network config file the PIN is read from. Ordinary requests write no file; the
GUI writes only its bounded launch/reload/power requests and atomic config saves under the config
lock. It logs to stderr.

The link never depends on it. A portal that cannot start leaves the link up, `portal=` in the state
file empty and, in hotspot mode, option 6 of the lease empty as it is with the portal off (no lease
names a DNS server that is not there). The holder looks at it every poll: a portal that died is
removed from `portal=` at once and started again, at most every 5 s. dnsmasq's option 6 is fixed when
the link comes up: a portal that could not start then gives that link no DNS option even after it is
started again later (until the link is brought up again), and one that dies later leaves leases naming a
DNS server that does not answer until it is back; in join mode a portal started for an address the network has
since renewed is stopped and started again for the current one.

| Request on port 80 | Answer |
|---|---|
| `Host` is `captive.apple.com` (or the agent is `CaptiveNetworkSupport`) and that client called `/release` | `200` with Apple's `Success` page |
| any other `Host` that is not the link's address or mDNS name | `302` to `http://<address>/` (which opens the GUI), never `204`, so a phone keeps mobile data |
| `GET /` | `302` to `http://<address>/gui`: the root always opens the GUI, so a phone's captive portal lands on it |
| `GET /api/services` | `{"name":"tinkerglass","id":"<4 hex>","hostname":"tinkerglass-<id>.local","address":…,"mode":"ap"&#124;"join","services":[{"id":…,"title":…,"port":…,"path":…}]}`, including the built-in `control` entry |
| `OPTIONS /api/services` | `200` CORS preflight (`Access-Control-Allow-Methods: GET, OPTIONS`, `Access-Control-Allow-Headers: *`, `Access-Control-Max-Age: 600`) |
| `GET /release` | the client's address is marked released (32 in RAM, gone with the link), `204` |
| `GET /gui`, `GET /control` | the self-contained goggle GUI page (`assets/gui.html`; 65,536 bytes in the contract), no CORS, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`, CSP with `frame-src` only for the Screen Cast HTTP port |
| `GET /gui/manifest.webmanifest`, `GET /gui/icon-*.png` | the phone web-app manifest and its icons (`icon-192.png`, `icon-512.png`, `maskable-512.png` beside `gui.html`); the same paths under `/control/` also answer |
| `GET /control/api/devices`, `POST /control/api/devices` | session required, local GUI only: the remembered browsers and forgetting them |
| `GET /control/api/state`, `GET /control/api/config` | session required; JSON status/apps and the settings schema with secret and PIN values left out |
| `POST /control/api/login`, `/logout`, `/action`, `/config` | `X-Tinkerglass-Control: 1` and own `Origin` when sent, with the hosted remote exception below; login establishes the session |
| anything else, or not a `GET` | `404` / `405` (POST is allowed only under `/control/api/`) |

In hotspot mode it also answers UDP 53 for `wifi.portal_names` (contract): `A` with the link's
address and TTL 0, an empty answer for `AAAA`, `REFUSED` at once for every other name, at most
`network.portal_dns_per_s` answers a second. A packet that is truncated, oversized, a response, has
more than one question, a name with a dot or a NUL inside a label, or a compression pointer that
does not point back into the question is dropped without a reply.

In both modes the portal also answers mDNS on UDP 5353 for `tinkerglass.local` (contract
`network.portal_mdns_name`) and for `tinkerglass-<id>.local`, an A record with the link's address
and TTL 120, to multicast `224.0.0.251` or back to the sender when the query sets the QU bit. A
non-legacy reply (multicast, or unicast for a QU query) has no question section (Avahi drops
replies that carry one) and ID 0; a legacy query from another port gets its ID and question
echoed, with TTL 10. Names in a query may be
compressed (Avahi sends A and AAAA in one packet, the second name a pointer); pointers that go
forward, into the header or in a loop are dropped. The
short `id` comes from the last two bytes of the Wi-Fi interface's MAC address. Network saves it
in `data/network/device_id` for later links and for `tg goggles`, even with the portal off. If
neither the saved id nor the MAC is available, the install receipt supplies a temporary id.
The portal receives `id=`; two goggles on the same network therefore
each have their own name (`http://tinkerglass-ab12.local/gui`), while `tinkerglass.local` stays
as the shared legacy name. The goggle GUI shows the name under Status. The mDNS socket binds every
address and joins the multicast group on the link's address; if that fails the portal still serves
HTTP and logs the reason. `network_portal.conf` `mdns=0` turns it off (tests do).
The [mDNS](#mdns) switch is a separate responder, off by default: with both on, both give the same
address for `tinkerglass-<id>.local`.

Limits and rules (section 5 of the plan): 8 connections, one request head of at most 2048 bytes and
2 s in total (a client that drips bytes is closed too, with no answer); header names are read
case-blind and only up to the blank line; a second `Host` or a malformed head is `400`; the
`Location` of a redirect is always the link's own address, never the client's `Host`; a `Host` that
is not the link's address (a slash, an at sign, another suffix) is a foreign host. Outside the GUI and control API, CORS follows the cast
bridge's rule: `https://` origins and `http://localhost`
or `http://127.0.0.1` (any port) are echoed with `Vary: Origin` and
`Access-Control-Allow-Private-Network: true`, nothing else is; `/api/services` also answers the
`OPTIONS` preflight, so the hosted web app can find goggles on the local network once the browser
grants local network access. `/release` keeps 32 addresses; a 33rd pushes out the oldest, so a client
that releases late still gets in.
Registrations are regular files only (no link, no FIFO), at most eight, listed by mod id, with a
title of printable ASCII and a path of `[A-Za-z0-9/_.~%?=-]`.

**Registering an app** (no mod is known by name): a mod that serves HTTP on the link writes
`run/<mod>/portal` (`network.portal_entry` in `contract.json`), `key=value` lines beginning with
`pid=` and `start=` as its status file does, then `title=`, `port=`, `path=` (a leading `/`).
The portal reads the run root on each request and ignores a file whose writer is gone or whose
values are out of range. Screen Cast writes it in 0.4.0.

### Goggle GUI (`/gui`, also `/control`)

The portal serves a single self-contained web page built from `web/gui/` with
`tg dev gui --dir=mods/network` into `assets/gui.html` (checked fresh by
`test/gui-asset.test.ts`). It is a plain HTTP web app for iOS Safari, the captive-portal webview and
PC browsers, with a compact responsive touch layout whose inline icons follow the repo's icon set,
and home-screen metadata: a web-app manifest plus 192/512/maskable PNG icons served next to the
page, and Apple mobile-web-app meta/link tags. Settings mods and controls fold into collapsible sections.
The portal is plain HTTP, so on Android Chrome/Vanadium it is not a secure origin: the browser
offers only a home-screen shortcut that opens in the browser, not a standalone app install.

**Hosted remote.** On `https://tg.popi.tech/app/`, choose **Use Wi-Fi instead** and **Find goggles**.
Allow local network access for discovery. The app checks `192.168.4.1`, `tinkerglass.local` and
addresses you entered. Use a device-specific `.local` name or IP for multiple goggles on one network.
**Remote** asks for the control PIN and provides status, buttons, app launch, Screen Cast start/stop
and installed mod settings (not secrets or Network's own settings). Only this exact HTTPS origin gets
control preflights and CORS responses on `/control/api/{login,state,config,action,logout}`.
Hosted config GET omits the Network mod and all of its values, including `ap_psk`; local GUI reads are unchanged.
The hosted app uses `token=1&remember=1` and keeps the 30-day token in the browser's local storage, per goggles id (never the PIN), and sends no cookies. Script running in that origin could read it: the app turns no text into markup or code and loads no third-party script, and mod panels run in opaque-origin sandboxes (docs/safety.md, "Remembered browsers"). Hosted requests cover
`login`, `logout`, `state`, `config` (read and save) and `action`; hosted actions are limited to keys,
launching apps and `screencast` (`on`/`off`). Hosted config writes refuse every secret value and PIN
and all of the Network mod's own settings (Wi-Fi credentials, hotspot, portal and PIN choices).
`reload` and `power` stay forbidden, including a hosted `apply=1` that would need a reload; save such
a change with `apply=0` and reload on the goggles. Use trusted Wi-Fi: the local HTTP hop, including the PIN, is not
encrypted. For live video with buttons, older portals or a browser that blocks local HTTP,
open the goggle GUI in its own tab. A sandboxed mod panel has an opaque origin, which the cast bridge
does not accept for network streams; USB Remote uses its separate video interface instead.

- **PIN login**: `POST /control/api/login` reads `control_pin` and its stat from one open file description
  on each attempt, retrying a write that changes metadata during the read. A large config is read only to
  the bound; an unreadable or unstable config answers 503 rather than guessing the public default. The
  PIN and store generation are reconciled before a credential is created. PINs compare in constant time,
  and any wrong PIN returns `401 Not accepted`. Five failures per
  client address lock it for 30 s (`429 Too many attempts`). A correct PIN opens a session:
  `tgctl[-<id>]=<32 hex>; HttpOnly; SameSite=Strict; Path=/` (no `Max-Age`: a session cookie). A
  PIN session lives in RAM, is bound to the client address, keeps at most 8 slots and ends after an
  hour **without use** (every request moves the end); a PIN change, a portal restart, a UI reload
  or a reboot ends it. The cookie is named for the goggles' id, so two goggles that share `tinkerglass.local`
  do not sign each other out, and the server tries every cookie of the name (a 0.5.8 cookie scoped
  to `/control` is put away at each login and never hides the new one). Webviews that drop cookies
  can ask for `token=1`; the response then also carries the token for the
  `X-Tinkerglass-Control-Token` header, kept in local storage under that goggles' id (the older unnamed
  key is used only when no id is reported). The PIN is never logged, returned or shown in status.
  Every session token keeps the scope it was minted in: a hosted session works only with the hosted
  origin and a local session never works there. `logout` clears the session and cookie.
- **Remember this browser**: `login` with `remember=1` (and an optional `label=`, at most 32
  printable characters) makes a **remembered browser** instead: a 48-digit random token, kept on the
  goggles only as its SHA-256 in `data/network/control_devices` (format 3: a header line with the PIN
  generation and the config file's stat, then a line per browser: id, hash, generation, scope, created,
  last used, label; mode 0600, written whole with fsync and an atomic rename; at most 16, the oldest by
  time, or the least recently used while times are unknown, makes room). `control_devices_generation`
  keeps the highest generation as a floor, so an older or exact pre-forget backup cannot revive a browser.
  Restoring the whole directory can roll back both files and is outside that guarantee.
  **Nothing in either file is derived from the PIN.** A store that another user owns or that anyone can
  write is refused for authentication, although Forget all can still remove it when the floor is verified.
  An unverifiable floor blocks generation changes rather than being replaced. The token is the cookie (`Max-Age`
  30 days, renewed at most every 10 minutes while the browser is used) or, for webviews and the hosted app,
  the `token` in the answer. It is **not** bound to the client address, so a phone that comes back with another
  lease stays in; it survives a portal restart, a UI reload and a reboot. It ends 30 days after its last use,
  when the control PIN changes, when it is forgotten, or when the file is removed (the file is read again
  whenever it changes, so deleting it forgets every browser at once).
  - *PIN change.* The store's generation moves on whenever the PIN changes and a record of another generation is
    never honoured. The portal compares the PIN and stat from the same file description, including ctime, even
    when the stat is unchanged, and the store keeps that stat for restart checks. A restored store below the
    persisted floor is revoked. Forget all advances the floor before it reports success. A PIN written while
    the portal was not running cannot be told from another Network setting written then, so such a change
    signs everyone out (never in).
  - *Time.* On a scale of its own: seconds follow `CLOCK_MONOTONIC` from the moment the wall clock is trusted
    (at or after November 2023 and not earlier than the newest time in the store), wall-clock jumps after that
    are ignored, and until then nothing expires and a browser in use is dated, from its use, once the clock is
    trusted. The periodic portal tick also anchors a trustworthy clock without waiting for a control request. A browser in use also trusts a set clock that is earlier than the store's newest time and moves
    future timestamps to it. No record outlives 30 days from its next use; an unused one is never extended.
    The policy and its limits are in docs/safety.md, "Remembered browsers".
  - Failed logins count and lock as before; a request that carries a token is not a login attempt, so a lock does
    not sign remembered browsers out. A remembered browser's scope is fixed when it is made, like a session's: a token
    made for the hosted app works only with that origin (and keeps the hosted limits below), a local one never
    with it.
  - `GET /control/api/devices` lists them (id, label, scope, `current`, seconds idle; never a token or a hash),
    `POST /control/api/devices` with `revoke=<id>` or `revoke=all` forgets them (local GUI only; the CSRF header
    applies), and `logout` forgets only the credential that authenticated it (the token header first when both are
    present). A failed revocation answers 503 and leaves that credential available to retry; both logout and
    `revoke=all` retry a pending floor write before completing it. Only a failed Forget all creates a retry receipt:
    it has a fixed one-session-lifetime expiry, and a login alone does not clear it. A completed retry needs the same
    credential; a PIN-session receipt also keeps its client-address binding and is superseded by a later enrollment
    or generation. An authenticated helper can finish a pending operation without replacing the original receipt.
    The portal's own tries at a pending write (every loop wake-up) back off 250 ms, 500, 1000, 2000, then every 4 s;
    a request that asks for the retry still tries at once. The Info tab of the GUI shows the list with Forget and
    Forget all. A write that cannot be kept (no data folder, full disk) leaves a plain PIN session and the answer says `"remembered":false`.
- **Live view**: when Screen Cast is running on the network link, the Live tab embeds its existing
  viewer (`http://<link address>:<http_port>/`) in an iframe sandboxed to scripts and its own origin,
  inheriting the viewer's WebCodecs or fMP4/ManagedMediaSource player (the iOS path). Other tabs keep the same player above the page
  or beside the Control buttons on wider screens. Expand returns to Live. Hide preview keeps the
  stream connected; use Stop on Live to end the cast. `frame-src` in the
  page CSP allows only that host and port. Start/stop uses core.menu launch requests
  (`screencast --network` and `screencast --stop`), so it starts on the network link only.
- **Settings**: `GET /control/api/config` reads the installed settings schema (`current/settings`)
  and each mod's `config/<id>.conf`, hides all secret and PIN values, and returns field metadata
  (type, options, range, unit, `live`, `when`, and for secret strings whether a value is set).
  `POST /control/api/config` accepts one mod's changed fields (`mod=`, `<key>=`, `apply=1`),
  validates and normalizes them like the console/config writer, and saves under
  `config/.lock` with temp file, fsync and atomic rename, preserving unknown lines. Live fields
  apply without a reload; any changed non-live field returns `reload_needed` and with `apply=1`
  writes `run/reload.req` atomically and returns `reloading`. The PIN change applies to new logins
  at once. For the hosted origin every secret value, PIN and Network setting is refused with `403`,
  and no field is changed.
- **Status and info**: `GET /control/api/state` returns the build version, battery from the pack's
  MCU line in `/blackbox/system/system.log`, the Network state file, Screen Cast status and
  configured HTTP port, and the launchable menu apps. All fresh state-changing actions require the
  session and CSRF header.
- **Actions**: `key` (`UP`/`DOWN`/`LEFT`/`RIGHT`/`OK`/`BACK` writes the same evdev events as
  `tg dev key`), `launch` (a non-hidden, non-toggle menu entry through a core.menu launch
  request), `screencast` (`on`/`off`), `reload` (`run/reload.req`) and `power` (`off`/`reboot`,
  `run/power.req`). There is no shell or arbitrary command endpoint. Bodies are limited to
  `network.control_body_max` bytes and oversized requests are refused with `413`.
- **Headers**: the page has a strict CSP (`default-src 'none'`, inline styles/scripts only,
  `connect-src 'self'`, `img-src 'self'` (the page's icon), `frame-src` the Screen Cast port, `frame-ancestors 'none'`, `base-uri 'none'`,
  `form-action 'none'`), `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer` and no CORS.
- **Hardware status**: host-tested only; key injection from `network_portal`, live view inside the
  iOS captive-portal sheet, Screen Cast launch requests and power requests have not been tried on
  goggles (docs/safety.md).

### State file `$TG_RUN_ROOT/network/network.state`

`key=value` lines, mode 0644, replaced atomically:

```
state=up                 starting | up | stopping (the file is absent or stale when down)
link=wifi                the kind of link (below)
mode=join                hotspot | join
pid=1234                 the holder; live when /proc/<pid>/comm is "network" and its start time is start
start=8812345            the holder's start time (field 22 of /proc/<pid>/stat); a reused pid has another
interface=wlan0
address=192.168.68.70    empty while starting
ssid=home
since=1764937000         unix seconds
band=5low                the band setting the link came up with
country=                 hostapd country on a 5 GHz hotspot, empty otherwise
portal=80                the captive portal's port while it runs; empty with portal off or a portal that is gone
starter_pid=1233         the process that reserved this attempt, retained when the holder takes over
starter_start=8812300    its /proc start time, paired with starter_pid
```

A reader checks `state=up`, that `pid` is alive (not a zombie) with comm `network` and the recorded
`start`, and uses `address`. The holder republishes address changes; `network status` and an
already-up `network up` read the interface's current address. A file whose process is gone or whose
pid was reused is stale: the next `up` replaces it, and `down` resets the interface it names
(unless DJI's Wi-Fi runs). `up` and `down` take an exclusive lock on `network.state.lock` while they decide what the
file means, the holder publishes itself and marks its teardown under it, and the file is published
complete.

### Home

The mod's row and card on the goggles' Home, its line in the LIVE footer and its two pills come from
`status` in the run directory ([docs/mods.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md), Home), written whenever the state
file changes and by the holder each poll, only when its text changes. It names the state's `pid` and
`start`: hotspot (green, the name, address and how many devices, one `device` line each: complete
rows of the ARP table on its interface, named from dnsmasq's leases), join (the network, address
and `signal`'s dBm as bars; amber below `network.weak_dbm`; the tag reads `public pw` while the
default hotspot password is in use), starting or stopping (amber); an up link's line ends with the last clock
sync. While the link is down there is no file and Home shows Off, or after a clock sync a grey file without `pid`:
Off, with that sync under it. A press that brings nothing up leaves a red file without `pid`
that says why and what to do, until the next state change replaces it; the Network page shows it under the switch:

| Cause | Reading | Line under it |
|---|---|---|
| join without a network name | Not connected | Set the network name and password in the web app |
| another setting the program refuses | Check the settings | the program's reason |
| DJI's Wi-Fi on | DJI's Wi-Fi is on | Turn the goggles' own Wi-Fi off first; nothing was touched |
| the network not joined (wrong password, out of range, outside `band`) | Not connected | the program's reason |
| anything else | Could not start | the program's reason |

The link's `up` tells them apart by its return value (`NET_FAIL_*` in `src/net_internal.h`); the log keeps the
full reason. The switch is on while the state file's holder lives.

### Clock

**Sync clock** on the Network page (`network clock`; `tg clock ntp` from a computer starts the same entry) sets
the goggles' clock from the NTP server in `ntp_server` (default `pool.ntp.org`, set in the web panel or with
`tg config network ntp_server=<host>`). With **Sync clock on connect** (`clock_sync`, off by default) the holder
starts one sync each time the link comes up, in a process of its own (`network clock --auto`) that the link never
waits for. It takes any route the goggles have, the link's or USB's. One sync runs at a time (`clock.lock` in the
run directory); a second press says so and does nothing.

- **The query**: one SNTP request (RFC 4330) whose transmit field carries 8 random bytes. The reply counts only
  from the address and port asked, with mode 4, version 3 or 4, leap indicator not 3, stratum 1 to 15 (a stratum
  0 kiss-o'-death is refused with its code), non-zero receive and transmit times, and our random bytes as its
  origin. The time is the four-timestamp offset added to the goggles' clock at the reply, and must lie between
  2026-12-20 (`ntp.floor_s`) and 20 years after it; NTP's 2036 wrap is handled inside that span. Plain SNTP is
  not authenticated: anyone on the network path can answer with a false time that passes these checks.
- **The set**: DJI's date service (`dji_sys`'s `sys_event_set_date`, DUSS ids in `contract.json` `duss`,
  measured on firmware 01.00.1600 only) through `/system/bin/duss_shell`, as `tg clock set` does: it writes the
  time and the whole-hour UTC offset the goggles keep, and the clock survives a reboot. The payload is the time
  when `msg_send` starts, sent `duss.send_lead_ms` early. Then the system clock must agree within 2 s.
- **DJI's files**: `duss_shell` keeps its route in `/data/dji/duss_shell.conf`, a path compiled into it. The
  sync runs it in a mount namespace of its own with a tmpfs over `/data/dji` (`/data` made private first), so
  DJI's directory is never opened for writing, and when the sync ends in any way, a kill or a power cut
  included, the mount is gone with it: there is nothing to restore. If the namespace cannot be made, the sync
  stops before `duss_shell` runs. `duss_shell` also takes `/tmp/dji_mb_ctrl_0x9001e07.flock` (the lock of its
  route role `test/diag`, which DJI's `upgrade_test` uses too) and never removes it: the sync removes that one
  file, by name, only when it was not there before and nobody holds its lock; a leftover is harmless (the lock
  dies with its holder, `/tmp` is cleared at boot).
- **Analog**: the call goes through DJI's 2.4 GHz agent (`dji_gfsk_agent`, route host `0x0e03`), which Analog
  FPV stops while it is on, and Quality of Life while its `rfkill_2g4_gfsk` is on. A sync then fails at once, before
  any query, with "DJI's 2.4 GHz service, which carries the call, is stopped (by Analog or the 2.4 GHz RF kill)"; on
  connect it is skipped and logged. The agent is back within a second after either.
- **What it says**: `clock` in the run directory (`id`, `ok`, `epoch`, `offset_minutes`, `server`, `auto`,
  `error`; the latest sync), with `--id=<id>` also `clock-<id>`, which no later sync overwrites (the caller
  removes it; the oldest go beyond `network.clock_keyed`, 8), a line in `network.log`, and the status: while the link is down the reading is Off with the last
  sync under it ("Clock synced 2026-12-20 10:57 GMT-6", or "Clock not set: " and why); while it is up the line
  ends with "clock 12-20 10:57" or "clock not set". `network clock` exits 0 when synced, 1 when not, 2 on bad
  usage, and prints the `clock` file.
- **Checked on hardware** (one Goggles 3, firmware 01.00.1600, 2026-12-20, an SNTP responder on a computer
  over the USB network): with the clock an hour behind, Sync clock from `tg clock ntp` and from the console
  left it 3 to 13 ms off the computer's; Sync clock on connect synced once, 4 s after the hotspot came up,
  and with Analog on it logged the skip and did nothing; with Analog on a press refused at once, and after
  leaving analog it worked again. A wrong origin, stratum 0, a time in 2099 and no answer were each refused
  as above. SIGKILL of the sync, of its `duss_shell` or of both, during `config` and during `msg_send`: DJI's
  `/data/dji` unchanged (listing, times), no mount left in any process; a sync killed while its `duss_shell`
  ran on left that `duss_shell`'s lock file in `/tmp`. **Not checked**: an NTP server on the internet (the
  goggles had no route), the web panel's two fields, power loss during a sync, other firmwares.

### Asking for a link from another mod

Add `"requires": ["network"]` and run `TG_PATH_CURRENT "/" TG_NETWORK_BIN` (the SDK's macros from
`tg_contract.h`; no shell, so nothing is expanded) with fork/exec and the two variables above,
argv `network up`, and allow it `TG_NETWORK_UP_MS` (SIGTERM on your own stop undoes the bring-up).
Read stdout. With `changed=1` the link is yours: keep `pid` and `start` and release it with argv
`network down --holder=<pid>:<start>`, which leaves a link that someone else has brought up since
(after a `network down` by the user) alone. With `changed=0` you did not bring it up: do not take
it down. One consumer owns a link: a second one that got `changed=0` loses it when the owner
releases it or the user takes it down, and sees that in `network status`.
Screen Cast only reads `network status`: it never acquires a link and never releases one.

## Links

Each mode names a link kind (`src/net_link.c`): `hotspot` and `join` are **wifi**. The CLI, the state
file and the holder do not depend on the kind; a link is three functions: `up` (configure the
interface and its address, and serve DHCP where the goggles host the network; or the reason, with
everything undone), `down` (idempotent, also what an earlier run left) and `alive` (the holder polls
it). `ssid` in the state file is empty for a link that is not Wi-Fi.

**usb-ethernet** (the goggles as a USB Ethernet device, CDC NCM) is a possible second kind and not
implemented: a mode (`usb`), its settings and a link. The NCM function would come from core's USB
mode, which builds the gadget within the controller's endpoint budget (`device/runtime/boot/boot.rc`),
not from the link; how is still to be agreed with the maintainer. The link would configure the
interface that mode provides and serve DHCP on it; consumers would not change, they read the same
state. One link is up at a time: before a second one can be up beside Wi-Fi, each link needs its own
daemons, because `wifi_down()` stops every daemon recorded in the run directory and resets the
`wlan` interface.

## Wi-Fi bring-up

`src/wifi*.c`; paths, tools and timeouts under `wifi` in `contract.json`.

- When no `wlan*` interface exists it makes sure `/data/misc/wifi/wifi_board_config.ini` exists
  (the driver reads it at load; copied once from `/vendor/firmware/wifi_board_ww.ini`, as DJI's
  `dji_network` does; DJI's file is never replaced: the one stock path docs/safety.md I1 allows),
  loads `cfg80211.ko` and `sprdwl_ng.ko` and waits up to 10 s for the interface.
- hostapd and wpa_supplicant run as the `wifi` user with control sockets in `sockets/` in the run
  directory (DJI's `/data/misc/wifi/sockets` is left alone): the program hands them their config
  and records their pids itself (they cannot write a pidfile in its run directory), also when
  their start failed or was stopped, finding the process by name and its config path on the
  command line. A daemon whose record cannot be written is stopped and `up` fails: `down` finds
  only what is recorded.
- The holder's polls (association, frequency) ask wpa_supplicant's control socket directly, from an
  abstract-namespace address: nothing is created in the run directory, which is on flash, each poll
  (`wpa_cli` would bind and remove a client socket there every time).
- Every bring-up command is killed by a stop (`tgd` kills the program 3 s after its SIGTERM); the
  rollback's commands are not.
- wpa_supplicant does not scan by itself on this driver: the program asks for a scan every 6 s
  until `wpa_state=COMPLETED`, at most 20 s ("wrong password or out of range" after that).
- The DHCP "script" of udhcpc is this program itself (`udhcpc -s`): no shell script to ship, and
  the leased address is set by the same code as the hotspot's. udhcpc runs once (`-q`); the script
  must record the lease (`dhcp.lease` in the run directory) for bring-up to succeed. The holder
  renews it at half its lifetime (`udhcpc -r <address>`, preserving a matching address and prefix).
  A renewal counts only when the script refreshes the record, not on udhcpc's exit status alone.
  Retries every `wifi.dhcp_retry_ms` cannot extend the old lease; a missing, malformed or expired
  record takes the link down.

## mDNS

A second switch, **mDNS** (More → tinkerglass → Mods → Network, below the Network switch), makes the goggles
answer to `<hostname>.local` (setting `hostname`, default `auto`: `tinkerglass-<id>`) with their IPv4 address, so a PC
reaches them by name instead of an address, and list themselves for DNS-SD, so a PC can find them without knowing
the name. It does not depend on the Network link: it answers on every interface that is
up, running, multicast-capable and has an IPv4 address, whether that is the hotspot or joined Wi-Fi (`wlan0`) or
the USB network (`rndis0`, 192.168.60.2). It is off after a boot, like the Network switch.

- **IPv4 only.** It answers A (and ANY) questions with the address of the interface the question arrived on, never
  another interface's. A question for AAAA is answered with an NSEC saying the name has no other type, so a resolver
  does not wait for an IPv6 address; no IPv6 is announced or answered.
- **A name of their own.** `auto` makes the name `tinkerglass-<id>`; the id is the last four hex digits of the Wi-Fi
  MAC, the same on every interface. It is read from DJI's copy, `/data/misc/wifi/softmac.bin`, which is there before
  the Wi-Fi driver loads. (The goggles have no `ro.serialno`, and all of them report the same USB serial.) Without
  that file the id is random, kept as `device_id` in the mod's data folder; an id kept there wins over the MAC. A name
  you set replaces it.
- **DNS-SD (RFC 6763).** Each goggles lists one instance, named like the host, of the service type
  `_tinkerglass._tcp`: `dns-sd -B _tinkerglass._tcp` (macOS), `avahi-browse -rt _tinkerglass._tcp` (Linux) or
  `dns-sd -L <name> _tinkerglass._tcp local` give every goggles' name and address, whatever they are called. The
  SRV record has port 0 (a discovery-only entry, as Apple's `_device-info._tcp`: there is no service behind it, the
  other mods bring their own ports); the TXT record has `txtvers=1` and `id=<id>`, the same four digits as the
  default name. A browse is answered with the instance's SRV, TXT and the address along, the type enumeration
  (`_services._dns-sd._udp.local`) with the type, and the announcements carry PTR, SRV, TXT and A. A web page
  cannot send mDNS, so the app cannot browse; the goggles show the name on the mDNS row (More → tinkerglass → Mods →
  Network: `Announcing`, then the name).
- **Changes are followed.** The interfaces are rescanned every second and at once when the kernel reports a link or
  address change (netlink): a new interface or address is announced twice, one second apart; an address that goes
  is withdrawn (a goodbye with TTL 0) while the interface is still there. Stopping withdraws every address.
  `hostname` is read each second: a rename withdraws the old name and announces the new one, without restarting
  anything.
- **A process of its own**, `mods/network/bin/network_mdns`: `toggle` (the switch), `up`, `down`, `status` and `run`
  (foreground). Its state file `$TG_RUN_ROOT/network/mdns.state` starts with `pid` and `start` like the Network
  state file, then `tone`, `value` (`Announcing` or `Idle` for an empty name), `hostname` and one
  `interface=<name>\t<address>` line per interface it answers on. The log is `mdns.log` in the same folder.
  Up and down, and the stop on SIGTERM, take the process down without leaving the state behind; a state file
  naming a process that is not a `network_mdns` (a reused pid) is not trusted.
- **What it does not do.** No probing or conflict resolution: a second device with the same name is not noticed. No
  known-answer suppression (a reply a peer already has is only redundant), no queries of its own, no DNS-SD subtypes.
  No random delay of 20 to 120 ms before a browse reply (RFC 6762 6), so the replies of several goggles on one network
  can collide. Only a sender on the interface's own subnet is answered, a multicast reply leaves out the records that
  went out on that interface less than a second ago, and unicast ones are limited to 20 a second. A resolver that does
  not use port 5353 (`dig -p 5353 @224.0.0.251`) gets a unicast reply with a TTL of 10 s.
- **On the goggles** (Goggles 3, SELinux permissive) it was checked over `rndis0`: resolving, browsing, the goodbye
  and `up`/`down`. The PC needs an address in 192.168.60.0/24, which the goggles do not hand out. Not checked: Wi-Fi
  clients and SELinux enforcing. Without netlink the scan alone finds changes, up to a second late (the log says so).

The values are in `contract.json` (`mdns`).

## Tests

`test/mdns.test.ts`: the packet code on hand-built packets (`test/mdns_driver.c`: questions, NSEC, QU, legacy,
compressed and malformed input, DNS-SD, announcements), then the program built for the host (`-DTG_MDNS_HOST_TEST`: another
port, the loopback interface counts) on Linux: answers over UDP, DNS-SD browses, the default name and its stored id, the live rename, `up`/`down`/`toggle`/`status`,
a stale state file, a taken port.
`test/network.test.ts` (Linux and a C compiler): the program built for the host with
`-DTG_WIFI_HOST_TEST`, a fake root (`TG_WIFI_ROOT`) and a command log (`TG_WIFI_DRY_RUN`): configs,
command order, refusals, board ini, stale daemons, down, the command runner (exit status, timeout,
stop), udhcpc's script and the lease renewal, band (scan lists, the out-of-band verdict, the
hotspot toggle and country, roaming out), `signal`, and the CLI contract (state file, holder,
`changed`, exit codes, toggle, `status --json`), the portal's start order, `portal=` and the off
case byte for byte, a portal that dies or a joined address that changes under the holder, the
default password's single source. `test/clock.test.ts`: Sync clock against a local SNTP server and a fake
`duss_shell` (the isolation needs unprivileged user namespaces, `unshare -Ur`; those tests are skipped without
them): DJI's directory and older lock files untouched, each refused reply, the 2036 wrap, the Analog refusal,
`--auto`, one sync at a time and a stop mid-call. `test/settings.test.ts`: the checks the app and `tg network` share. `test/portal.test.ts`:
the portal program built for the host (under the address and undefined-behaviour sanitizers when the
compiler has them), its policy table row by row, DNS on loopback sockets and a seeded in-process fuzz
of 900,000 packets, the head limits, `Host` and CORS, the registration reader, `/release` and its
bound, the sockets bound to the link's address only, no file written for ordinary requests, the real
program's detach and failed binds, PIN sessions and the token fallback, bounded key/launch/Screen
Cast/reload/power actions, state and settings API
masking/validation/atomic saves, and the GUI page headers. `test/gui-asset.test.ts` checks the committed `assets/gui.html` equals a fresh esbuild
bundle and fits the contract. Screen Cast's `test/net_ask.test.ts` runs its side against this
program.
