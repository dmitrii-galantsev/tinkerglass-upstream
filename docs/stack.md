# This branch: upstream's main, a few changes of ours, stock mods

`users/dgalants/upstream-mods` is upstream's `main` plus the commits listed below, in one linear
branch. No mod is changed here: the build takes every mod from its own repository, at the release or
the commit of our fork that [stack.json](../stack.json) pins. One command moves the base and the
pins forward, and keeps what it had whenever a step fails.

## What is on top of upstream

One commit per topic, each of which could be dropped or offered upstream alone. A later change to a topic is
folded into its commit at the next rebase, not stacked on top: `git commit --fixup=<commit>`, then
`git rebase --autosquash origin/main`.

| Commit, by subject | What, and where it stands |
|---|---|
| `loader: record a crash that used up the stack` | a stack overflow in a hook is recorded with its suspect |
| `usbd: run from RAM so an update can delete the old version` | #378; goes when it is merged |
| `install: survive an update to another SDK` | the new `tgd` takes the session over; upstream's open #317 fixes the same: drop ours when it lands |
| `cli: run a mod checkout's tests in this tree` | `tg dev test --mod`; open as #278 |
| `install: leave a mod's screenshots out of local installs` | a version on `/vendor` is about half the size |
| `mods: room for larger manifests and longer lists of options` | 16 KiB `mod.json`, 24 options, size checks before an install |
| `ui: a two-panel look for themes` | `TG_STYLE_PANELS`; open as #288 |
| `settings: sections, PINs and changes from outside` | section pages, `pin`, live refresh, toasts, toolkit helpers; SDK 1.11.0 of the earlier numbering |
| `cli: pick a pair of goggles by its name` | `tg goggles`, `--goggles`, the ADB transport cache |
| `cli: unset settings, and drive apps over MCP` | `tg config --unset`, `tg mcp`, `tg ui` for apps, keys and snaps in one shell |
| `proxy: serve builds of pull requests and commits` | builds of pull requests, branches and commits; not deployed: the public proxy has no build routes |
| `web: connect over the network, watch, and install from GitHub` | Connect, Screen, the dashboard, settings forms, "Add a mod from GitHub" |
| `stack: follow upstream and pin the mods` | this file, `stack.json`, `tg dev stack` and its page, the site tools, `tg dev viewer` and `gui`, the SDK number, the changelog block |

What it adds for mods and users is the first section of [CHANGELOG.md](../CHANGELOG.md), what it was tested with is
[stack-safety.md](stack-safety.md): both are apart from upstream's text, so that they do not conflict with it.

| Pin | Why not upstream's release |
|---|---|
| Analog FPV, `users/dgalants/analog-best` | Film look, auto-record, I/Q capture on request, power save |
| Network, `users/dgalants/network-portal` | the captive portal with the PIN-guarded goggle GUI, Set clock, 2.4 GHz by default on the clearest channel |
| Screen Cast, `users/dgalants/screencast-multi` | several viewers, the browser page, the clean analog picture, 60 fps |
| Themes, `users/dgalants/themes-stack` | the DJI theme, whose version moves apart from the open pull request |
| Quality of Life, our fork's `users/dgalants/qol-rfkill`: upstream with tinkerglass-mod-qol#10 (open), a version of its own so that an install does not pass for the original | `rfkill_2g4_gfsk` keeps DJI's 2.4 GHz remote module asleep |

Aircraft List, Background, OSD Fonts, PC Display and Sounds are upstream's releases.

The website plays the cast with Screen Cast's own player: `host/web` imports it as `#screencast/*`, which is
`mods-external/screencast/web`. So a build of the site, `tg web` and `svelte-check` need that checkout (the first
`tg dev build` makes it), and a pick of Screen Cast that has no `session.ts`, such as upstream's release, breaks them.

A mod's program for the PC is not in a pinned build, as only a release carries it. For Screen Cast build it once per
version, then `tg run screencast` takes it: `tg dev host --dir=mods-external/screencast`. PC Display's comes with
upstream's release (`tg mod` or the marketplace), not with this branch's build of it.

## Every day

```sh
tg dev build --experimental     # or tg dev push, tg web: all three see the same mods
tg dev stack                    # the base and where each stock mod comes from
```

The first build checks the pins out into `mods-external/<id>` (ignored by git; the only step that needs the
network) and installs the npm packages of a mod that has a `pnpm-lock.yaml`, without their scripts. After that a build only compares revisions.
The build's own rule does the rest: a checkout in `mods-external` replaces the tracked mod with the
same id ([dev.md](dev.md), "Local mod checkouts"). If a pin cannot be fetched the build fails; it
never falls back to the old tracked copy.

## The page

```sh
tg dev stack gui --open          # or the service below: http://127.0.0.1:8177/
```

Everything in this file is also one local page: the base and each mod with its source and whether
an update waits, the sources a mod could use instead, how each branch differs from upstream and
why, bump and push, build, an install on a chosen pair, undo. The page has
no logic of its own: every button runs the `tg` command named here and shows its output while it
runs, one at a time, with Cancel (as Ctrl-C would: it ends `tg`; a step already sent to the goggles
finishes). It listens on 127.0.0.1 only, refuses a foreign `Host` or `Origin`, and every call
carries a token the page was served with. Nothing touches the goggles until a button is clicked;
an install first shows its review and runs only what was shown.

The service is `deploy/tinkerglass-stack.service` (user unit `tinkerglass-stack`, port 8177), linked
from `~/.config/systemd/user`. It runs from this worktree: `systemctl --user restart tinkerglass-stack`
after changing the page or the server.

## Where a mod comes from

```sh
tg dev stack sources analog                               # what there is to pick from
tg dev stack pick analog release                          # upstream's newest release (stack.json's pin)
tg dev stack pick analog tag v0.5.0                       # one release, held
tg dev stack pick analog pr 21                            # an open upstream pull request
tg dev stack pick analog branch <fork URL> <branch>       # a branch of your fork, or of upstream
tg dev stack pick analog local ../tinkerglass-mod-analog-best   # your checkout (use <id> <checkout> is the same)
tg dev stack pick network tree                            # back to the tracked copy, for a mod stack.json does not pin
```

`stack.json` is the branch's own, committed state: upstream's releases. A pick is this machine's
choice and lives in `stack.local.json`, which git ignores: trying a pull request is not a commit, and
the tree stays clean for `refresh`. A release, branch or pull request pick is pinned by commit and
checked out into `mods-external/<id>` exactly like a stock pin, so nothing of yours is written.
`refresh` moves a branch pick to the branch's head and a pull request pick to its newest commit,
built first like any pin; a held release stays.

A local pick is a symlink in `mods-external`. Any checkout there whose `mod.json` has the mod's id
wins over the pin, whether `pick` linked it or you put it there, under any name; `tg dev stack` and
every build say which one is used. Your checkout is only read, with one exception that upstream's
build has for every mod: a changed `contract.json` makes it rewrite `gen/tg_<id>_contract.h` there.

Keep your work in a sibling directory and link it. `git worktree remove` of this worktree deletes
what is inside `mods-external` without asking. A pinned checkout you edit in place is left alone
from then on (the build says so); delete the directory to get the pin back.

`sources` (and the page's Sources) lists upstream's releases, the checkouts of that mod next to
this worktree with their branch and uncommitted state, the branches of your fork that upstream does
not have, and upstream's open pull requests with their checks (through `gh`, read only). Each
carries how many commits it is ahead of and behind upstream's `main`. The fork is the repository of
the same name under the owner of `stack.json`'s `"fork"`.

Mods with no pin and no repository upstream (a new mod of yours) go into `mods-external` as
upstream describes. A mod's tests run from its own checkout; through a symlink they need
`NODE_OPTIONS=--preserve-symlinks-main`.

## How and why a branch differs

```sh
tg dev stack platform                         # this repository's worktree branches, the fork, upstream's pull requests
tg dev stack diff analog <ours> <upstream>    # commit ids from sources or platform
tg dev stack hint analog <ours> <upstream>
```

`diff` (the page's Why) is git's own account: the commits on each side with their full messages,
ours grouped by the area their subjects name, what ours changes by directory, the files both sides
changed, and which of our commits have the identical patch upstream. For a pull request the page
adds its description. Nothing is summarised or reworded.

`hint` asks the decision model (the `decide` command) two things about the same facts: whether ours
is already upstream in substance, and how risky a bump looks. `sources --hint` asks which source it
would build from. The page shows the probability and marks an unsure answer. It is asked only when
you click, once per pair of commits (`out/stack/hints.json`), and nothing acts on it; without
`decide` or its server the hints are missing and nothing else changes.

## Bumping what is ours

```sh
tg dev stack bump platform                    # refresh's base step
tg dev stack bump analog local ../tinkerglass-mod-analog-best
tg dev stack bump analog fork users/dgalants/analog-picture-tuning
tg dev stack bump all                         # refresh, then every linked checkout and picked fork branch
tg dev stack push analog local ../tinkerglass-mod-analog-best --confirm=<commit>
tg dev stack bumps                            # what was bumped; tg dev stack undo <n>
```

A bump rebases onto upstream's `main` (`bump --merge <id> on` makes it a merge for that mod) in a
throwaway worktree of a cache repository under `out/stack`, builds the result alone against this
tree, and only then moves anything:

| Source | Moves | Refused when |
|---|---|---|
| a checkout next to this worktree | its branch, to the built result; the old commit stays as `refs/stack-backup/<date>/<branch>` in that repository | it has uncommitted changes, is on no branch, or changed while the bump ran |
| a branch of the fork | nothing yet: the result waits in the cache until `push` | the branch is checked out in a sibling checkout (bump that, then push it) |
| the platform branch | this worktree's branch, as `refresh` does, with the same backup ref | uncommitted changes |

A conflict or a result that does not build leaves the source exactly as it was and says where it
stopped. `bump all` goes on with the next one. `undo` puts a branch back on its backup, if the
checkout is clean and still at the bumped commit.

`push` is the only command here that writes to GitHub, and only to a repository of the owner of
`stack.json`'s `"fork"`: a URL of upstream's owner is refused before git runs. It needs
`--confirm=<the commit>` (the page's second click), pushes with `--force-with-lease`, and for a
prepared fork bump refuses if the fork's branch moved since the bump. On GitHub it pushes as that
owner (`gh auth token -u <owner>`), whichever account `gh` has active.

## Updating

```sh
tg dev stack refresh --dry-run   # what would move
tg dev stack refresh             # move it
tg dev stack refresh --no-base --local   # a branch pin to the mod checkout's unpushed head (push the mod first)
```

| Step | Does | When it fails |
|---|---|---|
| base | fetches upstream's `main`, rebases this branch onto it, runs `stack.json`'s `verify` commands (typecheck, full build), commits contract headers the build regenerated. A branch with merge commits since the old base is first put on a line on that base, each merge's tree folded in, and the result must have the old tip's tree (a plain rebase drops what a merge's author resolved) | a conflict aborts the rebase; a failed verify resets the branch. Either way the branch is where it was. The message names the conflicting commit and files, or the rebased commits to fix |
| each stock mod | finds the highest `vX.Y.Z` tag, checks it out under `out/stack`, builds it alone against this tree (compile, link, ELF checks, panel) | that mod keeps its pin; the others still move |
| pins | writes `stack.json`, commits only that file (`mods: update stock …`, with compare links), brings `mods-external` to the new pins | |

It refuses to start with uncommitted changes to tracked files, exits 1 when anything was kept back,
and does nothing when run again. A mod under a local checkout still gets its pin moved; the checkout
is not touched. Nothing is pushed or published, and no other worktree or repository is written.
A rebased base keeps the old commit as `refs/stack-backup/<date>/<branch>` (`tg dev stack undo`).

A pin is a commit id, so git checks what it fetches. Which commit a release tag names is upstream's
word: read the compare links in the pin commit before installing.

`"track"` is `release` (the highest `vX.Y.Z` tag), `tag` (stay at `ref`), `pr:<n>` or a branch name.
`"make"` names a script of the mod's that writes assets it does not commit (OSD Fonts); it runs with node in each new checkout.
To add a stock mod, add its entry to `stack.json` with any `rev` and run `refresh`. To stop using
one, delete the entry; the next build removes its checkout.

`refresh --manual` is for a base that conflicts: instead of aborting, the rebase (both passes, when the
branch has merges) runs in a scratch worktree, `out/stack/rebase`, with rerere on, and stops at the conflict.
The message says where, and the commands to continue: resolve, `git add`, `git -c rerere.enabled=true rebase
--continue`, then move the branch with `git reset --hard <that worktree's HEAD>` and run the `verify` commands.
The branch stays where it was until you do; a second `--manual` run refuses while that rebase is stopped.

By hand, for a conflict: `git rebase <upstream commit>`, resolve, `tg dev build --experimental`,
commit a regenerated `device/sdk/tg_contract.h` (its merge driver keeps the base's copy).

## Installing for good

Every install is permanent. This one is upstream's `tg install`, with a core-only build of this
branch and one archive per mod built from the same checkouts:

```sh
tg dev stack pack               # out/stack/install: the core bundle and one zip per mod (not those switched off)
tg --goggles <pair> install --bundle=<core zip> <mod zip>... --dry-run   # the review; then --yes instead
```

The page's Review an install and Install do exactly this; `tg dev stack off <id>` (the row's checkbox)
leaves a mod out of it. A mod that is installed and not named stays. To test one mod, `tg dev push <id>
--yes --no-boot-start` installs it with start at power-on off, so a restart brings back the stock goggles.

## Publishing

```sh
tg dev stack tracks [--goggles=<pair>]          # every track and what is off about it
tg dev stack apply users/<you>/feature           # the branch's missing commits, then --confirm
tg dev stack scrub [--base=<commit>]             # the privacy scan's words in our unpushed commits, then --confirm
tg dev stack sync <id> --to=<fork commit>        # a mod kept in the tree, from its fork; none is today
tg dev stack merge analog <branch>... --name=<new> --version=<v>   # feature branches into a new mod branch, then --confirm
tg dev stack version analog <v>                  # the version everywhere it is asserted, then --confirm
tg dev stack squash <branch> <base> --message="area: what"
tg dev stack release analog --zip=<site's analog.zip>   # then --confirm
tg dev stack site [--work=<dir>]                 # build and stage; --confirm uploads, publishes, verifies
tg dev stack push platform --confirm=<commit>    # and every other branch of platform.branches
```

Where things live on this machine is `stack.publish.json` next to `stack.json`, untracked like
`stack.local.json`: the checkout of each mod's repository (`tracks.<id>.repo`), the fork branch an
in-tree mod follows (`tracks.<id>.branch`), the platform branches to show, and the site (`site`: URL,
ssh target, stage, docroot and backup paths with `{rev}`, the server config whose hash must not
change, addresses to check, the work directory, the mods of the field bundle, the mods whose
source is published, extra privacy patterns and retired names and paths), and `scrub`, the map `scrub` uses
(`{"<word>": "<replacement>"}`, e.g. a device id to a made-up one).

| Command | Does | Acts only with |
|---|---|---|
| `tracks` | per track: the pin, the fork branch's tip, the local checkout, the release tag, the release asset's sha256 (from the API), what the site's `files/` index and `SHA256SUMS` serve, and with `--goggles` what that pair runs. Flags: unpushed, dirty, local or pin behind the fork, tree behind the fork, version not bumped (the tag's commit differs from the source in more than README and docs), no tag, no asset, asset differs from the site, site or goggles on another version | (reads only) |
| `apply` | `git cherry` of the branch against this one: commits already here are skipped (same patch id, or same author, date and subject, which a rebase that resolved a conflict keeps), the rest are cherry-picked oldest first. A conflict puts the branch back and names the commit and files (or git's message when it is not a file conflict). `--base` limits it to the commits after that one | `--confirm` |
| `scrub` | finds what the push scan finds (`site.privacy`, any case) in the messages and added lines of the commits since `--base` (default: the merge-base with the fork's tip, else upstream's `main`), proposes the `scrub` map's replacements (whole words, in the match's case: `p0d1`, `P0D1` to `q2e3`, `Q2E3`), and lists matches the map has no word for. With confirm it rewrites those commits: every file a commit differs from the base in gets the replacement as a whole, so later commits never conflict, and the new tip's tree must equal the old one's unless the tip itself held a match (reported). The old tip stays as `refs/stack-backup/<date>/<branch>`. Refuses a tree with uncommitted changes. Exits 1 while matches without a replacement remain | `--confirm` |
| `sync` | applies the fork's diff from the tag of the tree's version (or `--base`) to `--to` (default: the fork branch) under `mods/<id>`, leaves out repository files and files the tree never had, changes plain `mod.json` values in place (rewrites it when more changed), brings every file the fork's `mod.json` names (`assets`, `images`, `icon`) that the tree lacks, or that is one of the repository files above, and says so in the plan, rebuilds `assets/gui.html` and `assets/viewer.html`, commits `mods: sync <Name> <version>`. The rebuilt pages also go back to the fork branch as a commit on `--to` in the mod's checkout (working tree untouched); the branch moves when it is not checked out elsewhere, or is checked out clean at `--to`, and waits for a push | `--confirm` |
| `merge` | in a scratch worktree of the mod's checkout, from `--into` (default its HEAD): one merge commit per branch with the repository's merge driver; with `--version`, conflicts whose sides differ only in version strings take that version, and the version is then set as `version` does. A conflict in `mod.json` is resolved by its structure (parsed base, ours and theirs): arrays such as `assets` keep both sides' entries, a scalar both sides changed keeps ours, `version` takes `--version` (without it that conflict stands), and the file keeps our side's formatting; each is reported. Lists every file both sides changed where a plain text merge conflicts or gives other bytes (mergiraf's joins): read those. A real conflict makes nothing | `--confirm` makes the branch `--name` |
| `version` | replaces the mod's current version with the new one in every tracked file that names it exactly (mod.json, tests, headers, the README; not a changelog), shows the README's status line for its words, commits `<id>: <version>` | `--confirm` |
| `squash` | one commit on the base: the branch's own tree when it descends from the base, else `git merge-tree` onto it with the same patch id; makes `<branch>-squash` only when the change is the same | (local branch only) |
| `release` | tag `v<version>` of the commit's `mod.json` on the fork, GitHub release `<name> <version>` (`--title` with `{name} {version} {id} {tag}`) marked latest (`--not-latest`) with the zip as `tinkerglass-mod.zip`. Refuses a tag that exists at another commit (the version was not bumped) and says "current" when the tag exists with this asset. With confirm: the CI workflow and Actions off, tag push, release, asset downloaded back and compared, Actions and the workflow back, runs the tag queued cancelled | `--confirm` |
| `site` | `tools/site/build.py` (bundles, mod zips, static site, site test), `stage.py` (files index, sources, SHA256SUMS, privacy scan); then `stage.py --upload` (copy and read back), `publish.py` (backs up the live tree, swaps it in, checks the server config), `verify.py` (every file at every address, retired paths gone). Steps can be named: `site verify` | `--confirm` for upload, publish, verify |

A publish is then: `tracks`; `merge` and `version` in the mod's checkout; `apply` what is new to the
stack branch and `refresh --no-base --local` for the pins; build and push it (`push platform`, which takes `site-publish` along); `site`, then `site --confirm`; `release <id>` for each mod whose version moved,
with the staged zip; `tracks` again until it says ok. A rollback of the site puts the backup directory
(`site.backup` of that rev) back in place of the docroot.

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

- Not validated on hardware as a whole: see [stack-safety.md](stack-safety.md). The page's goggles buttons have
  only run against a stand-in `tg`.
- Upstream's platform pull requests are listed, not usable as a base. `tg dev push --pr=<n>` tries
  one's CI bundle.
- `apply` runs this tree's code: a branch that adds a stack verb is brought here by hand once
  (cherry-pick or fast-forward); the error for an unknown verb says so.
- A push of a local checkout or of the platform takes its lease from what the fork holds when the
  push starts. Only a prepared fork bump is tied to the commit it was made from.
- SDK 1.15.0 is this stack's number, not upstream's (1.10.0). When upstream reaches it with something else, ours moves
  up again, and with it the `sdk` range of the mods that need our helpers (Analog, Screen Cast: `^1.11.0`).
- The tree's `mods/network` and `mods/pcdisplay` are upstream's old copies and are not built.
