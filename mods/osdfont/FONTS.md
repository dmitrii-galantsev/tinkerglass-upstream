# Fonts in osdfont

The files in `assets/` are converted from the sources below by `gen_atlas.py`: rasterised or
rescaled to the cap heights of the four stock OSD faces and stored as 8-bit coverage. The mod's
own code is AGPL-3.0-or-later; the fonts keep their licence.

| File | Source | Licence |
|---|---|---|
| `inav24.ofa` | INAV's digital OSD set, `resources/osd/digital/default/24x36` in [inav-configurator][inav] | GPL-3.0, `LICENSE-INAV-GPL3.txt` |
| `atkinson.ofa` | Atkinson Hyperlegible 1.006, Copyright 2020 Braille Institute of America, Inc. | SIL OFL 1.1, `OFL.txt` |

The preferred form of the GPL art (what to edit, and what `inav24.ofa` is built from) is in that
repository at the linked commit. `README.md` has the commands that rebuild both files.

Nothing of DJI's art is in these files: `dji` serves nothing, and what an atlas lacks stays with
the stock engine on the goggles. A font you upload stays under its own licence.

[inav]: https://github.com/iNavFlight/inav-configurator/tree/95504dcea167685e2f9adb08f5f17d6ff1a7462f/resources/osd
