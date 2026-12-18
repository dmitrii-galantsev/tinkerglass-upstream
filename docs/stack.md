# This branch: upstream's main, a few changes of ours, stock mods

`users/dgalants/upstream-mods` is upstream's `main` plus the commits listed below, in one linear
branch. Mods we do not change are not kept here: the build takes them from upstream's own mod
repositories, at the release [stack.json](../stack.json) pins. One command moves the base and the
pins forward, and keeps what it had whenever a step fails.

## What is on top of upstream

| Commits (oldest first) | What |
|---|---|
| `network: add captive portal, goggle GUI and cast viewer`, `network: fix mDNS discovery for Avahi` | Network 0.5.5 (captive portal, PIN-guarded goggle GUI, mDNS name per pair), multi-viewer Screen Cast 0.5.1 with the browser page, `tg goggles` / `--goggles`, `tg mcp`, `tg dev push --quick`, Home temperatures. Both mods stay in `mods/`: their host code imports them |
| `web: …` (14 commits) | try mods and platform PRs from GitHub builds, pick the goggles pair, the bench OSD look, the goggles dashboard |
| `docs: record the Network, Screen Cast and Home temperature checks` | docs/safety.md rows for the above |
| `network: default the hotspot and join band to 2.4 GHz` | Network 0.5.6 |
| `stack: …` | this file, `stack.json`, `tg dev stack` |

Stock, from upstream's releases: Analog FPV, Aircraft list, Background, OSD fonts, PC Display,
Sounds. The tracked copies of those in `mods/` are upstream's and older (Analog 0.3.2); nothing here
edits them, and the build does not use them.

## Every day

```sh
./tg dev build --experimental     # or ./tg dev push, ./tg web: all three see the same mods
./tg dev stack                    # the base and where each stock mod comes from
```

The first build checks the pinned releases out into `mods-external/<id>` (ignored by git; 6 s for
the six, the only step that needs the network). After that a build only compares revisions.
The build's own rule does the rest: a checkout in `mods-external` replaces the tracked mod with the
same id ([dev.md](dev.md), "Local mod checkouts"). If a pin cannot be fetched the build fails; it
never falls back to the old tracked copy.

## Your own checkout instead of stock

```sh
./tg dev stack use analog ../tinkerglass-mod-analog-grade   # a symlink in mods-external
./tg dev stack use analog --stock                           # back to the pinned release
```

Any checkout in `mods-external` whose `mod.json` has a stock mod's id wins over stock, whether
`use` linked it or you put it there, under any name. The stock checkout steps aside; `tg dev stack`
and every build say which one is used. Your checkout is only read, with one exception that upstream's
build has for every mod: a changed `contract.json` makes it rewrite `gen/tg_<id>_contract.h` there.

Keep your work in a sibling directory and link it. `git worktree remove` of this worktree deletes
what is inside `mods-external` without asking. A stock checkout you edit in place is left alone
from then on (the build says so); delete the directory to get stock back.

Mods with no stock pin (a new mod of yours) go into `mods-external` as upstream describes.
Their tests run from their own checkout; through a symlink they need
`NODE_OPTIONS=--preserve-symlinks-main`.

## Updating

```sh
./tg dev stack refresh --dry-run   # what would move
./tg dev stack refresh             # move it
```

| Step | Does | When it fails |
|---|---|---|
| base | fetches upstream's `main`, rebases this branch onto it, runs `stack.json`'s `verify` commands (typecheck, full build), commits contract headers the build regenerated | a conflict aborts the rebase; a failed verify resets the branch. Either way the branch is where it was. The message names the conflicting commit and files, or the rebased commits to fix |
| each stock mod | finds the highest `vX.Y.Z` tag, checks it out under `out/stack`, builds it alone against this tree (compile, link, ELF checks, panel) | that mod keeps its pin; the others still move |
| pins | writes `stack.json`, commits only that file (`mods: update stock …`, with compare links), brings `mods-external` to the new pins | |

It refuses to start with uncommitted changes to tracked files, exits 1 when anything was kept back,
and does nothing when run again. A mod under a local checkout still gets its pin moved; the checkout
is not touched. Nothing is pushed or published, and no other worktree or repository is written.

A pin is a commit id, so git checks what it fetches. Which commit a release tag names is upstream's
word: read the compare links in the pin commit before installing.

`"track"` in `stack.json` is `release`, or a branch name to follow that branch's head. To add a
stock mod, add its entry with any `rev` and run `refresh`. To stop using one, delete the entry and
its directory in `mods-external`.

By hand, for a conflict: `git rebase <upstream commit>`, resolve, `./tg dev build --experimental`,
commit a regenerated `device/sdk/tg_contract.h` (its merge driver keeps the base's copy).

## Installing for good

`tg dev push` is a try in RAM that a restart undoes. A lasting install is upstream's marketplace
flow, with a core-only build of this branch and one archive per mod built from the same checkouts:

```sh
./tg dev build --core-only --out=out/core
./tg dev pack --dir=mods-external/analog      # writes out/tinkerglass-mod.zip: move it before the next pack
./tg dev panel --dir=mods/network && ./tg dev pack --dir=mods/network --panel=out/panels/network
./tg --goggles <pair> mod plan --bundle=<core zip> <mod zip>...   # then mod apply with its --confirm
```

The three build steps were run here (2026-12-17). `mod plan` and `mod apply` with their output were
not: no goggles were used for this branch.

## Not in this branch

Parked, not lost. Each is a commit of the old stack, kept by the `archive/*` tags on `private`:

| Old layer | Commit | What it had |
|---|---|---|
| analog-calm | `106359b1` | Analog 0.5.0 in the tree with the weak-signal decoder (`weak_picture`, upstream mod PR #14, still open there) |
| ui-popup-regions | `bc7fb5fc` | sparse popup regions and kept display HAL handles; only Fox Hunt used them |
| radio-manager | `2fcb274c` | Radio Manager 1.0.0, SDK 1.5.0 radio headers, tgd's radio journal and reconcile, Analog 0.6.0 on the radio lease, `tg analog` field converter |
| coord-integration | `a8fc113b` | Fox Hunt 0.6.0 (Phase, Real View hunt, headband antennas) |
| realview | `a433e1d5` | RAM-only Real View experiments |
| network-fox | `9bf4eeb7` | the Fox Hunt companion in the goggle GUI |
| analog-newest | `0effe53a` | Analog 0.6.2: the fork's superset of v0.6.0 (field recorder, grade, `hunt_overlay`, idle timeout, headband levels) |
| try-mods-prs | `32acf4e3` | the same web commits as here plus the Fox Hunt page, nav entry and HUD capture |

Stock Analog v0.6.0 has none of the fork's analog additions named above. One that is wanted again
goes on top of the stock repository as a local checkout, or upstream as a PR.

## Open

- Not validated on hardware as a whole: see [safety.md](safety.md).
- Network and Screen Cast are the two mods still changed in the tree. Upstream's own repositories
  for them are at 0.3.2 and 0.4.1; when upstream drops the tracked copies, they move to branches of
  those repositories and get an entry in `stack.json` with that branch as `"track"`.
- The first two commits change SDK headers without a new SDK number. A mod built against them can
  pass the `sdk` check on goggles that lack the change: release nothing that needs them.
