#!/usr/bin/env python3
# Render the UI fonts into small glyph atlases (.tgf) the goggles read with no
# font engine. Run after changing sizes or glyphs; the outputs are committed:
#   python3 device/lib/ui/font/gen_font.py
# Needs Pillow. Fonts: Atkinson Hyperlegible and Atkinson Hyperlegible Mono (SIL OFL 1.1, see OFL.txt).
#
# The humanist set (humanist-*.tgf, a theme's font set 1; the mono face is the default set's) is rendered from
# Adobe's Source Sans 3 (SIL OFL 1.1, see OFL-SourceSans3.txt), whose files are not kept here:
#   SOURCE_SANS_DIR=<dir with SourceSans3-Regular.ttf and SourceSans3-Semibold.ttf> python3 gen_font.py --set=sourcesans
# release 3.052R, https://github.com/adobe-fonts/source-sans/releases/tag/3.052R (TTF-source-sans-3.052R.zip), sha256 of
#   SourceSans3-Regular.ttf  4644c81b86ec9caaa76b634889968ed3c4f4f52f054855933acc7c2b21e53b0f
#   SourceSans3-Semibold.ttf a3f4f8dcf343a8f24dc61951de93f3ba1558b15cd250ba24af8a40e957081b7d
# Only glyph bitmaps of the characters below are kept. A set is the font set of tg_style_ext.font.
#
# .tgf, little-endian:
#   "TGF1", u16 size_px, u16 line_h, u16 ascent, u16 count, u32 reserved
#   count x { u32 codepoint, u16 w, u16 h, i16 xoff, i16 yoff, u16 advance, u16 0, u32 offset }
#   8-bit coverage rows of every glyph (offset is relative to the end of the table)
# xoff/yoff place the glyph box relative to the pen position at the top of the line.
import hashlib
import os
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
# face -> (file, variable-font instance or None)
FACES = {"regular": ("AtkinsonHyperlegible-Regular.ttf", None), "bold": ("AtkinsonHyperlegible-Bold.ttf", None),
         "mono": ("AtkinsonHyperlegibleMono.ttf", b"Regular")}
# name -> (face, size in px)
FONTS = {"body": ("regular", 34), "strong": ("bold", 34), "small": ("regular", 26), "title": ("bold", 52),
         "mono": ("mono", 26)}
# humanist set: file -> sha256 (the face to name), name -> (face, size in px); sizes match DJI's menus (a 30 px label, 24 px rail text)
SANS = {"regular": ("SourceSans3-Regular.ttf", "4644c81b86ec9caaa76b634889968ed3c4f4f52f054855933acc7c2b21e53b0f"),
        "semibold": ("SourceSans3-Semibold.ttf", "a3f4f8dcf343a8f24dc61951de93f3ba1558b15cd250ba24af8a40e957081b7d")}
EXTRA = "·…–—‹›°×"
CHARS = [chr(c) for c in range(32, 127)] + list(EXTRA)
# What the humanist set holds is what the UI draws. Printable ASCII that no label, option, unit or text of the toolkit
# or of the mods in this tree uses is left out of every face, and the title face (hero values, page titles) keeps
# letters, digits and common punctuation. A character a face lacks is drawn from the toolkit's own face of the same
# name (ui_font.fallback), so a label that does use one still shows it, in the other typeface.
UNUSED = "#$@^|~"
BODY_CHARS = [c for c in CHARS if c not in UNUSED]
TITLE_CHARS = [c for c in CHARS if c.isalnum() or c in " .,:;%/+-'()!?&" + EXTRA]
SANS_FONTS = {"humanist-body": ("regular", 30, BODY_CHARS), "humanist-strong": ("semibold", 30, BODY_CHARS),
              "humanist-small": ("regular", 24, BODY_CHARS), "humanist-title": ("semibold", 40, TITLE_CHARS)}


def build(face: str, px: int, path: Path | None = None, chars: list[str] = CHARS) -> bytes:
    file, instance = FACES.get(face, (None, None))
    font = ImageFont.truetype(str(path or HERE / file), px)
    if instance:
        font.set_variation_by_name(instance)
    ascent, descent = font.getmetrics()
    table, data = [], bytearray()
    for ch in chars:
        x0, y0, x1, y1 = font.getbbox(ch)
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        adv = round(font.getlength(ch))
        img = Image.new("L", (max(w, 1), max(h, 1)), 0)
        if w and h:
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255)
        table.append((ord(ch), w, h, x0, y0, adv, len(data)))
        if w and h:
            data += img.tobytes()
    head = b"TGF1" + struct.pack("<HHHHI", px, ascent + descent + px // 6, ascent, len(table), 0)
    tab = b"".join(struct.pack("<IHHhhHHI", cp, w, h, xo, yo, adv, 0, off) for cp, w, h, xo, yo, adv, off in table)
    return head + tab + bytes(data)


def main_sans() -> int:
    src = os.environ.get("SOURCE_SANS_DIR")
    if not src:
        print("set SOURCE_SANS_DIR to the folder with Source Sans 3's TTF files", file=sys.stderr)
        return 1
    for face, (file, digest) in SANS.items():
        if hashlib.sha256(Path(src, file).read_bytes()).hexdigest() != digest:
            print(f"{file} is not the release this set was made from", file=sys.stderr)
            return 1
    for name, (face, px, chars) in SANS_FONTS.items():
        out = HERE / f"{name}.tgf"
        blob = build(face, px, Path(src, SANS[face][0]), chars)
        out.write_bytes(blob)
        print(f"{out.name}: {len(blob)} bytes")
    return 0


def main() -> int:
    if "--set=sourcesans" in sys.argv:
        return main_sans()
    for name, (face, px) in FONTS.items():
        out = HERE / f"{name}.tgf"
        blob = build(face, px)
        out.write_bytes(blob)
        print(f"{out.name}: {len(blob)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
