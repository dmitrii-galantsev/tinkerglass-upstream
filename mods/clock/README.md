# Clock

Set the goggles' date and time from the CLI, the web panel, or NTP on the goggles. The time is
set through DJI's own `sys_event_set_date` DUSS call, which also writes the GFSK RTC, so it
survives a reboot. There is no `/dev/rtc` on Goggles 3; a plain `date` command does not persist.
What has been checked on the goggles and what has not is in [docs/safety.md](../../docs/safety.md).

## Ways to set it

- **CLI**: `tg clock` shows the goggles' time, offset and configured NTP server.
  - `tg clock set` sets the goggles to this computer's current time.
  - `tg clock set --epoch=SECONDS`, `tg clock set --utc="YYYY-MM-DD HH:MM:SSZ"`, or
    `tg clock set --local="YYYY-MM-DD HH:MM:SS"` sets a chosen time. `--offset=±HH:MM` changes
    the timezone offset too; without it the goggles' current offset is kept.
  - `tg clock ntp [--server=HOST[:PORT]]` asks the goggles to read the time from an NTP server.
- **Web panel** (the Clock mod's card in the app): shows the goggles' time, sets it to this
  computer's time, sets a chosen local time and UTC offset, or syncs over NTP using the
  `ntp_server` setting.
- **On the goggles**: More → tinkerglass → Mods → Clock → **Sync over NTP** runs the same NTP
  query without a host. The mod's Home row and page show the last result and any failure.

The NTP server setting (`ntp_server`, default `pool.ntp.org`) takes a hostname or IPv4 address,
optionally with `:PORT` (default UDP 123). The goggles' current network must reach it. On a
network without DNS (for example the Network mod's join, whose DHCP lease adds no default route),
set an IPv4 address on that LAN or add the route yourself; the clock mod does not alter routes.

## How the date is set

`sys_event_set_date` is index `0x4a` in `dji_sys`'s DUSS descriptor (`cmd_set 0x0`). Its payload
is 9 bytes: local time as little-endian `year u16`, then `month`, `day`, `hour`, `min`, `sec`,
then a signed little-endian `int16` UTC offset in minutes east (for example
`ea070c100d262798fe` is 2026-12-16 13:38:39 at GMT-6). It also updates the timezone and forwards
the time to time-sync peers.

The program sends it through `/system/bin/duss_shell` with a temporary configuration whose
`target_host` is the GFSK agent (`0x0e03`), which can route to `glass:1` (`0x1c01`). A
`target_host` of `0x1c01` would run the shell inside `dji_sys` and fail with `-1007`. The
temporary `/data/dji/duss_shell.conf` and the `dji_mb_ctrl_*.flock` files in `/tmp` it creates are
removed afterwards; an existing `duss_shell.conf` is restored. A successful response is
`resp_len 1` with data `00`.

## Files and values

The mod's own values are in `contract.json` (generated into `gen/tg_clock_contract.h`):
- `clock/*`: program name and the files in `run/clock/` (`result` for the last request, `home` for
  Home and the page, `lock` serialising runs).
- `duss/*`: the `duss_shell` path, temporary config path and cleanup patterns, hosts and IDs.
- `ntp/*`: default server, port, timeout, epoch offset and checked stratum range.
- `time/*`: accepted year range and offset limit.

The program writes `run/clock/result` as `key=value` lines (with `id`, `state=done`, `action`,
`ok`, and on failure `error`), which the panel reads after a launch request. It holds the process
briefly after answering so `core.link`'s ready check sees it (short-lived menu apps otherwise
exit before a launch request's `ready` check). `home` uses `tg_status.h`'s lines (`tone`, `value`,
`detail`, `short`) and persists the last set or NTP result.

## Tests

`pnpm test` runs `test/clock.test.ts` (shared date math, payload and manifest checks),
`test/clock_c.test.ts` (the C core and program compiled for the host with a fake `duss_shell`, plus
an NTP round trip against a local UDP server) and `host/cli/test/clock.test.ts`.
