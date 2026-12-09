# Trace format

A trace is one JSON file: `{ "meta": {...}, "frames": [ {...}, ... ] }`. The prototype plays it with
`index.html?trace=trace.json`. `node gen-trace.mjs [out.json] [seed]` writes a synthetic 60 s one (20 Hz, 1201
frames, about 0.6 MB). A trace from the C simulator or the recorder replaces it without code changes.

Every field below except `t` and `head` may be missing. The loader fills a missing field with a neutral value
(see "Missing fields"), so a half-finished trace still plays.

## Conventions

- Angles in degrees. Azimuth positive to the right (clockwise seen from above), elevation positive up.
- Head frame (hub): x forward, y right, z down. `yaw` positive turns the head right, `pitch` positive looks up,
  `roll` positive drops the right side. Rotation order is yaw, then pitch, then roll (ZYX, head to world).
- World frame: gravity aligned, z down, x is the head's yaw zero, y is yaw 90. A world direction for azimuth `az`
  and elevation `el` is `(cos el cos az, cos el sin az, -sin el)`.
- `fix.az`, `fix.el` and `truth.az`, `truth.el` are **world** angles by default (`meta.fix_frame: "world"`), the
  same thing the estimator smooths. With `meta.fix_frame: "head"` they are relative to the head at that frame and
  the loader converts them with the frame's `head`.
- Levels in dB on the meter scale, higher is stronger. `meta.range_db` is the span the bars and the level bar draw
  (default `[-100, -30]`); the top of the span is the clip level.
- Times in seconds. Frames need not be evenly spaced; the loader sorts them by `t`.

## meta

| Key | Type | Default | |
|---|---|---|---|
| `freq_mhz` | number | 5806 | tuned frequency; the channel chip shows `R5 5806` when it matches a channel |
| `bw_mhz` | number | 10 | |
| `signal` | `"steady"` or `"bursts"` | steady | chip icon |
| `duty` | 0 to 1 | 1 | burst duty, shown with `bursts` |
| `range_db` | `[lo, hi]` | `[-100, -30]` | bar and level-bar span |
| `ant_az` | 4 numbers | `[-45, 45, 135, -135]` | boresight azimuth of antenna 1 to 4 in the head frame (head icon petals) |
| `fix_frame` | `"world"` or `"head"` | world | see above |
| `units` | `"m"` or `"ft"` | m | informational; the HUD's own `units` setting decides |
| `clip_db`, `events`, `generator`, `seed`, `note` | any | | ignored by the HUD, kept for people |

## frames[]

```json
{
  "t": 17.35,
  "head": { "yaw": 112.4, "pitch": -3.1, "roll": 1.8 },
  "fix":  { "az": 77.2, "el": 5.1, "sigma_deg": 22.4, "conf": 54, "state": "FIX", "ambiguous": false },
  "dist": { "m": 118, "f": 2.2, "trend": -1, "band": "mid" },
  "ant":  [-62.1, -58.4, -66.0, -70.3],
  "clip": [false, false, false, false],
  "suspect": [false, false, false, false],
  "gain_db": -13, "level_db": -58.4, "peak_db": -57.9,
  "ring": [-70.2, null, "... 72 numbers or null ..."],
  "heat": null,
  "truth": { "az": 75, "el": 4, "dist_m": 120 }
}
```

| Field | Meaning |
|---|---|
| `t` | frame time, seconds |
| `head` | `yaw`, `pitch`, `roll` of the head in the world frame (the hub's attitude) |
| `fix.az`, `fix.el` | estimated bearing of the transmitter (world frame, see above) |
| `fix.sigma_deg` | angular uncertainty, degrees; drives the reticle ring, the arrow sway and the heat spread |
| `fix.conf` | confidence 0 to 100; drives arrow alpha (0.4 to 0.9), the pips, the map alpha |
| `fix.state` | `SEARCH`, `TURN`, `FIX`, `BEHIND`, `NEAR`, `LOST`, `NOCAL` or `STALE`. The HUD also derives BEHIND itself from a `FIX` or `STALE` with the relative azimuth over 90 degrees (80 to leave); a trace may emit `BEHIND` directly |
| `fix.ambiguous` | the posterior has a second lobe; the HUD draws an outline-only arrow there |
| `fix.alt` | optional `{az, el}` of the second lobe; default is `az + 180`, same `el` |
| `fix.lost_s` | optional seconds since the signal was lost, for the `0:12` timer; default counts from the state change |
| `dist.m` | estimated distance in metres, or `null` when none |
| `dist.f` | the interval factor `f = 10^sigma_x`; the interval is `m/f` to `m*f`. A number is shown only when `f <= 3`, otherwise the band word |
| `dist.trend` | integer -2 to 2: negative closing (chevrons up, green), positive opening (chevrons down, amber), magnitude is the number of chevrons |
| `dist.band` | `vnear`, `near`, `mid`, `far` |
| `ant` | four antenna levels, dB, in antenna order 1 to 4 |
| `clip` | four booleans, red cap on the bar |
| `suspect` | four booleans, amber mark on the bar (the antenna's mean innovation is off) |
| `gain_db`, `level_db`, `peak_db` | receiver gain step, composite level, peak-held level (the tick on the level bar) |
| `ring` | 72 numbers, level in dB at each world heading `5 * b` degrees (bin `b` is centred on `5b`, `b = 0` is world azimuth 0), `null` for a heading never visited. The HUD normalises it to the last 14 dB below the strongest bin and does the peak hold and the decay itself. A frame without `ring` keeps the previous one |
| `heat` | optional 72 arrays of 24 numbers 0 to 1: `heat[b][j]` is the posterior mass at world azimuth `5b` and log range cell `j`, `x_j = log10(3) + (j + 0.5)/24 * 3` (3 m to 3 km). Missing: the HUD builds `p_az[b] * pdf(x_j)` from `fix` and `dist` (see README). A frame without `heat` keeps the previous one |
| `truth` | optional ground truth `{az, el, dist_m}`, never drawn |
| `screen` | optional `"HUNT"` (default), `"PICK"` or `"CAL"` |
| `cal` | optional, with `screen: "CAL"`: `{ looks: [72 numbers 0 to 4], beacon: {az, el}, rate: deg/s, turn: 1 to 4 }`. `looks[band*24 + sector]`, bands up, level, down; sector `s` is centred on head azimuth `15 s` |
| `spectrum` | optional, with `screen: "PICK"`: `{ mean: [160 dB], peak: [160 dB] }` for 5100 to 5895 MHz in 5 MHz steps |

## Missing fields

| Missing | Value used |
|---|---|
| `fix` | state `SEARCH`, conf 0, sigma 90 |
| `fix.state` unknown | `SEARCH` |
| `dist` | no distance, band far |
| `ant`, `level_db` | bottom of `range_db` |
| `clip`, `suspect` | all false |
| `ring`, `heat` | the last frame's, else none (the HUD synthesises the heat map only) |
| `meta.*` | the defaults above |

## Playback

Between two frames the loader interpolates `head` (yaw by the short way), `ant`, `level_db`, `peak_db`, `gain_db`,
and, when both frames have the same `fix.state`, `fix.az/el/sigma_deg/conf` and `dist.m` (in log) and `dist.f`.
Everything else holds the earlier frame's value. The HUD runs at the display rate, so a 20 Hz trace is smooth.
