# osdfont

Draws the flight OSD in **Atkinson Hyperlegible** instead of DJI's typeface.

The four stock OSD faces are bitmap resources compiled into the UI library. The renderer asks
its font engine for each glyph through exported functions, so this mod answers three of them
from a pre-rasterised atlas and passes everything else through:

| Hook | Ours | Otherwise |
|---|---|---|
| `EwFntGetGlyphMetrics` | box, origin and advance of our glyph | passthrough |
| `EwFntIsGlyphAvailable` | yes for the codepoints we ship | passthrough |
| `EwFntLoadGlyph` | copy 8-bit coverage into the renderer's surface | passthrough |

Consequences worth knowing:

- only codepoints in the atlas change; DJI's glyph stays for everything else, so nothing turns
  into tofu and the OSD **icons** (separate objects, not glyphs) are untouched;
- `face=off` is byte-identical to stock — no glyph is served, nothing else is modified;
- the stock font resources are never written to; switching is a config change that reloads the
  UI, no reboot.

`atlas.h` is generated from the font that ships with the UI code
(`device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf`, SIL OFL 1.1 — see `OFL.txt`):

```sh
python3 mods/osdfont/gen_atlas.py     # rewrites atlas.h; needs Pillow
```

It picks one rasterisation size per stock face so that the ink height of `T` matches the stock
face (13/16/22/22 px), and emits baseline-relative metrics — origin = FreeType's `bitmap_left`
and `-bitmap_top`, advance = the font's own advance — which is exactly what the engine's
`XFntGlyphRes` fields mean.

```sh
./tg dev build --only=osdfont --experimental
./tg dev push osdfont --experimental
./tg config osdfont face=all|osd22|osd26|osd32|osd38|off
./tg dev push --undo
```

Scope is the OSD only: the ten `DuFontPlain*` UI faces are deliberately not touched.

SPDX-License-Identifier: AGPL-3.0-or-later
