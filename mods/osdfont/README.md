# osdfont

Choose the typeface of the flight OSD — DJI's own (default), a bundled one, or your own.

The four stock OSD text faces are bitmap resources compiled into the UI library. The renderer
asks its font engine for each glyph through exported functions, so this mod answers three of
them and passes everything else through:

| Hook | Ours | Otherwise |
|---|---|---|
| `EwFntGetGlyphMetrics` | our glyph's ink, **DJI's advance** | passthrough |
| `EwFntIsGlyphAvailable` | yes for the codepoints we ship | passthrough |
| `EwFntLoadGlyph` | copy 8-bit coverage into the renderer's surface | passthrough |

Two rules make it safe:

- **Layout is DJI's.** The advance (and the horizontal placement of the ink inside it) comes from
  the stock face, only the shapes are ours. Serving our own advances made text wider than the
  space the OSD reserved, and Embedded Wizard then started shrinking and redrawing the label.
- **Anything we do not have stays DJI's.** Missing codepoints, DJI's OSD icons (separate bitmap
  objects, not glyphs) and every other UI font fall through untouched, so nothing turns into
  tofu. `font=dji` serves nothing at all and is byte-identical to stock.

## Bundled fonts

| Setting | Source | Licence |
|---|---|---|
| `dji` | DJI's own faces | — |
| `inav` | INAV's 24×36 character set (`resources/osd/digital/default/24x36`) | GPL-3.0, see `LICENSE-INAV-GPL3.txt` |
| `atkinson` | Atkinson Hyperlegible | SIL OFL 1.1, see `OFL.txt` |
| `uploaded` | `data/osdfont/osd.ofa`, written by the app | yours |

The INAV/Betaflight character sets are **uppercase only** — 0x20–0x5F is text and 0x60–0xFF is
symbols — so lowercase codepoints are served with the uppercase glyph, and nothing above 0x5F is
taken from the pack. Their cap height (22 px) is native for the OSD 32 px and 38 px faces and is
scaled for 22 and 26.

## The .ofa atlas

One file holds all four faces:

```
u32 magic "OFA1", u16 version 1, u16 faces (4)          faces are 22, 26, 32, 38 in that order
faces × { u16 ascent, u16 descent, u16 glyphs, u16 0, u32 rec_off, u32 blob_off }
per face: glyphs × 16 B { u16 code, i16 ox, i16 oy, u8 w, u8 h, u8 advance, u8 0, u8 0, u8 0, u32 off }
8-bit coverage per glyph at blob_off + off, w × h, row-major
```

Built offline (needs Pillow) from either a TrueType file or an INAV/Betaflight/Walksnail PNG
pack; the outputs are committed. The INAV set comes from the commit the bundled file is built from
(sources and licences: [FONTS.md](FONTS.md), installed with the licence texts next to the atlases):

```sh
git clone --filter=blob:none --sparse https://github.com/iNavFlight/inav-configurator
git -C inav-configurator sparse-checkout set resources/osd
git -C inav-configurator checkout 95504dcea167685e2f9adb08f5f17d6ff1a7462f

python3 mods/osdfont/gen_atlas.py --inav inav-configurator/resources/osd/digital/default/24x36
python3 mods/osdfont/gen_atlas.py --ttf device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf \
    --out mods/osdfont/assets/atkinson.ofa
```

## Trying it

```sh
./tg dev build --only=osdfont --experimental
./tg dev push osdfont --experimental
./tg config osdfont font=inav|atkinson|dji
./tg dev push --undo
```

Scope is the OSD text only: the ten `DuFontPlain*` UI faces are deliberately not touched.

SPDX-License-Identifier: AGPL-3.0-or-later
