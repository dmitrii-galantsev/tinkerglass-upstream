# Fox Hunt HUD prototype

Browser prototype of the `foxhunt` mod's HUD on a 1920 x 1080 canvas. It fixes the look and the math so the C
rasteriser (`hud/fh_raster.c`, `fh_arrow.c`, `fh_map.c`, `fh_hud.c`) is a mechanical port. Design source:
`design.md` sections 4.1 to 4.6. No build step, no CDN, no fonts to fetch.

## Run

```sh
cd mods/foxhunt/hud/proto
python3 -m http.server 8000          # ES modules need http, not file://
# http://localhost:8000/                       manual mode, drag the head
# http://localhost:8000/?trace=trace.json      replay (play, pause, scrub in the dev panel)
# http://localhost:8000/?state=behind          start in a state (search turn fix behind near lost nocal stale pick cal)
node gen-trace.mjs [out.json] [seed]           synthetic 60 s trace, format in TRACE.md
python3 shots.py [outdir] [name ...]           headless screenshots and layout checks (needs playwright)
```

Query: `trace=`, `ts=` (start time), `state=`, `panel=0` (hide the dev panel), `shot=1` (no animation loop, for
scripts), `debug=1` (draw the safe area and every element box), `cfg={"arrow":"Flat"}` (settings as JSON).

Keys (dev panel button or `P` opens the panel, collapsed by default): `1` to `9`, `0` force a state
(SEARCH TURN FIX BEHIND NEAR LOST NOCAL STALE PICK CAL); arrows or mouse drag turn the virtual head, `Q E` or shift
drag roll it, `R` resets it (3 degrees a press, 15 with shift); `A D` target azimuth, `W S` elevation, `[ ]`
confidence, `- =` distance, `, .` uncertainty; `M` minimap mode (heading up, north up, off); `X` arrow mode (3D,
Flat, Off); `Z` spectrum strip; `B` fake backdrop (for legibility over video); `G` element boxes; `Home` re-zero;
`Space` play or pause (spins the head in CAL). In PICK the arrows are the stick: left and right jump between found
signals, up and down tune by 5 MHz. Dragging while a trace plays adds an offset to the traced head.

## Module map

| File | What |
|---|---|
| `math3.js` | rotations (ZYX), slerp, direction from azimuth and elevation, seeded RNG |
| `theme.js` | 1920 x 1080, safe area, `F`, camera constants, palette, heat ramp, plate drawing |
| `icons.js` | every icon as vector paths in a 24 x 24 box (no glyphs, no images) |
| `frame.js` | frame normalisation (defaults, world/head conversion), synthetic heat, ring normalisation, first harmonic, distance text, channel names |
| `source.js` | `ManualSource` (scenes, a plausible antenna and ring model, calibration looks) and `TraceSource` (loader and interpolation) |
| `arrow.js` | the mesh, orientation, projection, face culling and sorting, shading, neon rim, flat arrow |
| `map.js` | the minimap: per-pixel heat and rim bitmap, rings, wedge, markers, no-signal sweep |
| `hud.js` | the HUD state (smoothing, peak hold, state derivation, on-target, colours) and every hunt element |
| `screens.js` | PICK (spectrum) and CAL (coverage ring) |
| `dev.js` | keyboard, mouse and the panel |
| `main.js` | canvas, loop, `window.__fh` (the hook `shots.py` drives) |
| `gen-trace.mjs`, `trace.json`, `TRACE.md` | trace generator, its output, the format |
| `shots.py` | screenshots for every state, arrow orientations and layout checks |

## What the C port must reproduce

Constants: `W,H = 1920,1080`; safe area `(160,90)` to `(1760,990)`; `F = 2726`; camera `f = 1080`, tilt 25 degrees,
`z0 = 6`, centre `(960, 330)`. All of it is in `theme.js`.

**Frames.** `R = Rz(yaw) Ry(pitch) Rx(roll)` (head to world), explicit entries in `math3.js rotFromEuler`.
`u(az, el) = (cos el cos az, cos el sin az, -sin el)`. Head-frame direction `h = R^T u`; relative
`az = atan2(h_y, h_x)`, `el = asin(-h_z)`.

**World smoothing.** `u_s = slerp(u_s, u, min(1, dt / 0.15))`, in the world frame only. The last good `u` is kept
for LOST.

**Arrow orientation** (`arrow.js arrowBasis`): `f = R^T u_s`; `up_w = R^T (0,0,-1)`; `up_h = (0,0,-1)`;
`m = |f x up_w|`; `up = normalize(lerp(up_h, up_w, smoothstep(0.1, 0.3, m)))`; `r = normalize(f x up)` (if the length
is under 1e-4: `(0,1,0)` made orthogonal to `f`); `t = r x f`.

**Mesh.** Outline `N(1,0) BR(-0.1,0.8) SR(0.1,0.3) TR(-1,0.3) TL(-1,-0.3) SL(0.1,-0.3) BL(-0.1,-0.8)` (x nose, y
right), extruded to `z = +-0.12` (z up): 14 vertices, 9 faces (top and bottom cap of 5 triangles each:
`012 025 056 234 245`; 7 side quads of 2 triangles) = 24 triangles. Outward normals: caps `(0,0,+-1)`, sides the
outline edge normal.

**Projection.** `p = size * (a_x f + a_y r + a_z t)` (head frame); screen axes `X = p_y, Y = p_z, Z = p_x`;
`Y' = Y cos t - Z sin t`, `Z' = Y sin t + Z cos t + 6`, `t = 25 degrees`;
`pixel = (960 + 1080 X / Z', 330 + 1080 Y' / Z' + bob)`. `size = 1.3` (arrow size M), times the on-target pulse.
`bob = 8 sin(2 pi 0.8 T)` px.

**Culling, order, shading.** A face is front facing when `n_cam . g < 0` (`n_cam` the normal through the same
screen-axes and tilt mapping, `g` the mean of its vertices in the camera frame, camera at the origin). Sort the
visible faces by mean `Z'`, far first. Colour `body * (0.35 + 0.65 max(0, n_cam . l))`, `l = normalize(-0.5,-0.6,-0.62)`
(camera frame: x right, y down, z away), then a vertical gradient over the arrow's screen bounding box from `x1.2`
at the top to `x0.8` at the bottom. Draw the body into a layer at full opacity and blend the layer once with
`alpha = 0.4 + 0.5 conf/100`.

**Neon rim and halo.** Each visible face's outline, far to near; a nearer face first erases the rim of what it
hides (the rim is its own layer). Four passes per edge: width 11 at 0.16, 6.5 at 0.34, 3.2 at 1.0 (rim colour mixed
25 percent toward white), 1.3 at 0.95 white. The rim layer is blended at `0.55 + 0.45 conf/100`. Halo, behind the
body: the silhouette outlines stroked at widths 60, 40, 24, 12 with alpha 0.04, 0.06, 0.09, 0.13 in the rim colour.

**Colours** (`body`, `rim`): cyan `(38,98,255)`, `(86,236,255)`; green `(28,190,104)`, `(160,255,200)`; amber
`(255,140,20)`, `(255,224,130)`; grey `(110,120,136)`, `(165,176,192)`. Green when on target (`|az| < 5`, `|el| < 10`,
conf over 50, not behind), amber when behind, grey and outline only (3.5 px, no body, no halo) when conf is under 20,
in TURN and in LOST (dashed). Colours ease with `dt / 0.18`, the arrow's fade with `dt / 0.25`.

**Sway and pulse.** In the world azimuth: `az += sigma sin(2 pi 0.5 T)`, sigma clamped to 60, none in LOST. On
target entry: `size *= 1 + 0.12 sin(pi t/0.5)` for 0.5 s and the halo doubles.

**Horizon and reticle.** Pinhole `x = 960 + F h_y / h_x`, `y = 540 + F h_z / h_x` for `h_x > 0.05`. Horizon: the
points of world elevation 0 every 1 degree of azimuth over the head yaw +-60, ticks every 5 degrees (0.45 degree
long), 15 (0.9) and 45 (1.4), drawn in a clip rectangle `(160, 176, 1600, 394)`. Reticle at the projection of `u_s`
(not shown when outside that rectangle or behind): ring radius `clamp(max(40, F tan sigma), 40, 420)`, dashed under
conf 40 and in LOST.

**Minimap** (centre `(1740 - 140k, 970 - 140k)`, `k` = 0.75, 1, 1.2). Disc radius `130k`, rim `130k` to `140k`.
`r(d) = k (20 + 106 clamp(log10(d/dmin) / log10(dmax/dmin)))`, Auto range 3 m to 3 km. Per pixel: angle from up
`theta = atan2(dx, -dy)`, world azimuth `az = theta + rot` with `rot` = head yaw (heading up) or the re-zero yaw
(north up); `bf = az / 5`; bilinear in azimuth (wrapping) and in the radial cell `jf = (log10 d - log10 3) / 3 * 24
- 0.5`. Heat colour from the ramp (`0 (5,10,44)`, `.25 (10,58,176)`, `.5 (22,224,255)`, `.78 (255,225,72)`, `1 white`),
alpha `min(1, 1.5 v) * (0.3 + 0.65 conf/100)` over the disc `(7,13,24)` at 0.62. Rim: ring value `v` through the
ramp at `0.08 + 0.92 v`, alpha 0.95; a never-visited sector is `(70,84,102)` at 0.28. Ring value
`v = clamp(1 - (max - level)/14)` per sector.
Peak hold on both maps: `H = max(H exp(-dt/tau), now)`, `tau` = 30 s (setting). LOST freezes both and blends the
colours toward grey by `lostT / tau` (alpha down to 0.45). Synthetic heat when a trace has none:
`p_az[b] = exp(-0.5 (angdiff(5b, az)/sigma)^2)`, `pdf = exp(-0.5 ((x_j - log10 d)/s_x)^2)` with `s_x = max(log10 f,
0.06)`, or `s_x = 0.7` centred on the middle of the range when `f > 3`; normalised to a maximum of 1.
Head wedge 44 degrees; own marker; hollow tick at north (heading up); amber solid tick at the ring's first
harmonic (`atan2(sum v sin, sum v cos)` over visited sectors, needs 12); white dot at the strongest cell since
re-zero; destination marker at `(az, r(d))` or on the rim when `f > 3`; rings at 10 m, 100 m, 1 km.

**Elevation ladder** `(1436, 710)`, 12 x 240: scale `120/45` px per degree, ticks at 0 and +-30, marker at the
smoothed world elevation, head pitch window `pitch +- 11.2` degrees.

**Bars and level bar.** `v = clamp((dB - lo)/(hi - lo))` over `range_db`; bars 22 x 180, fill from the bottom.

**Distance text.** Two significant digits at most: under 10 m round to 1, under 100 to 5, under 1000 to 10, then
km with one decimal (ft and mi likewise). Number shown only when `f <= 3`, with `m/f to m*f` below it; otherwise the
band word.

**Calibration ring.** Centre `(960, 520)`; 24 sectors of 15 degrees (sector `s` centred on head azimuth `15 s`, top
is forward); three bands by radius: up `70..140` for `el 90..15`, level `140..250` for `15..-15`, down `250..320` for
`-15..-90` (linear inside a band, `elToR`). A cell fills in 4 steps from `looks`.

## Where this differs from `design.md`

Listed so the design can be updated; none of it needs hardware.

- **Arrow size**: M is `size = 1.3` (the design leaves the scale open; 1.0 read too small for the hero).
- **Alpha**: 4.3 gives both a flat 0.75 and 0.4 to 0.9 by confidence; the prototype uses the confidence rule.
- **Sort faces, not triangles**: 9 faces by mean `Z'` rather than 24 triangles; same result, fewer sorts.
- **Up-vector fallback**: the hard switch at `|f x up| = 0.2` becomes a smooth blend (0.1 to 0.3), no jump when the
  target passes overhead.
- **Glow**: three scaled silhouettes about the centroid drift off the shape (the tail glowed more than the nose);
  stroked outlines of the silhouette stay on it. The rim is drawn per face with hidden-line removal; drawing every
  edge of every visible face showed edges behind other faces.
- **Reticle radius** `F tan sigma` reaches 1700 px at sigma 30: capped at 420 and clipped to `y 176..570`.
- **Layout collisions in 4.4**: the numbers 1 to 4 under the antenna bars (`y 940..972`) hit "G -12 -62 dB" at
  `y 956`. Bars moved up to `y 716..896`, numbers at `y 918`, gain text at `y 966`. The head icon is centred on the
  bars at `(388, 806)`. The spectrum strip is 780 wide, not 800, because the ladder's elevation number reaches
  `x 1346` at `y 950`.
- **Text size**: the range-ring labels were "tiny" in 4.5, against the 28 px rule. They are 28 px, stacked along the
  160 degree spoke of the minimap so they do not overlap.
- **Glyphs**: the trend chevrons, the edge chevrons and the above or below hint are vector paths, never arrow characters.
- **Ring normalisation** was unspecified: sector level against the strongest sector, 14 dB span.
- **Heat cells** are always 3 m to 3 km; the map range setting changes only how they are drawn.
- **NOCAL** draws the flat arrow from the ring's first harmonic, dashed amber; **TURN** draws the grey outline arrow
  swaying by sigma, because the design lists no arrow for it.
- **STALE** keeps the arrow and the message "Check cal"; the state chip shows the amber triangle.

## Not checked

Frame time on the goggles; fonts (the prototype asks for Bahnschrift, then condensed system fonts, the C port uses
the UI toolkit's); colours on the real panel and over a real video feed (the fake backdrop only tests contrast).
