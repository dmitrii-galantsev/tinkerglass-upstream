# The mods stack

`users/dgalants/stack-mods` in [dmitrii-galantsev/tinkerglass-upstream](https://github.com/dmitrii-galantsev/tinkerglass-upstream)
is the [stack](https://github.com/dmitrii-galantsev/tinkerglass-upstream/blob/stack/STACK.md) built the other way:
a core-only platform plus every mod as its own release archive, as they would ship from separate repositories with
[#36](https://github.com/tinkerglass-org/tinkerglass/pull/36)'s marketplace. It is unreviewed code for
DJI Goggles 3 on firmware `01.00.1600`.

Every push builds the prerelease [`stack-mods-latest`](https://github.com/dmitrii-galantsev/tinkerglass-upstream/releases/tag/stack-mods-latest):
`tinkerglass-core-<version>.zip` (platform and core modules only), `<id>-<version>.zip` for network, screencast,
analog, background, pcdisplay and sounds (each made by `tg dev pack` from a copy of the mod outside the checkout),
and `STACK-MODS.txt` (the parts and heads it was built from, and the assets' SHA-256).

## Install

From a checkout of this branch (`pnpm install` first), with the goggles connected:

```sh
gh release download stack-mods-latest -R dmitrii-galantsev/tinkerglass-upstream -D stack-mods
core=$(ls stack-mods/tinkerglass-core-*.zip)
./tg mod plan --bundle="$core" stack-mods/{network,screencast,analog,background,pcdisplay,sounds}-*.zip --temporary
./tg mod apply --bundle="$core" stack-mods/{network,screencast,analog,background,pcdisplay,sounds}-*.zip --temporary --confirm=<printed by plan>
```

Leave out the archives you do not want (Screen Cast needs Network). `--temporary` installs to RAM until the goggles
restart (`./tg dev push --undo` ends it at once); without it the plan installs on `/vendor`. Mods installed earlier
from a bundle must be named again or listed in `--remove=`. #36's web app also takes mod ZIPs beside repository
URLs in its Marketplace (`./tg web --bundle="$core"` serves it with this platform); that path has not been tried
with these archives yet.

## Parts

| Order | Part | What it adds |
|---|---|---|
| 1 | tinkerglass-org `main` | the platform |
| 2 | [#36](https://github.com/tinkerglass-org/tinkerglass/pull/36) (stv0g) | marketplace, `tg dev pack`, sandboxed panels, `tg mod plan/apply` |
| 3 | `users/dgalants/stack-mods-fix36` | keeps the tracked mods, `--experimental` and their tests after #36 |
| 4 | [#89](https://github.com/tinkerglass-org/tinkerglass/pull/89) | a mod's own `contract.json` |
| 5 | [#90](https://github.com/tinkerglass-org/tinkerglass/pull/90) | SDK 1.1.0, the core bumps, releases of an older SDK minor |
| 6 | [#79](https://github.com/tinkerglass-org/tinkerglass/pull/79) | Network, Screen Cast (USB, Wi-Fi, `tg screencast --serve`) and their console rows |
| 7 | `users/dgalants/stack-analog` | Analog FPV ([#84](https://github.com/tinkerglass-org/tinkerglass/pull/84), MacieGx) with the stack's analog work |
| 8 | `users/dgalants/stack-mods-glue` | each mod's constants in its `contract.json`, manifests (authors, links, `requires`), the network panel on PanelClient, Screen Cast's site-carried panel, this file, `stack-mods.sh` and the release workflow |

`./stack-mods.sh status` shows which part moved; `./stack-mods.sh rebuild` rebuilds the branch from the parts
(rerere replays the known conflict resolutions); `./stack-mods.sh publish` pushes it to the fork.
