// tg dev stack against throwaway repositories: an "upstream" platform, a mod repository with release
// tags, and a work clone that pins it. No network, no NDK: the mod check is a stand-in that refuses a
// checkout holding a file named BROKEN, and the base's verify command does the same for the tree.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, lstatSync, mkdirSync, readFileSync, readlinkSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { tmpDir } from "../../leftovers.ts";
import { selectBuildMods } from "../src/build.ts";
import { refresh, use, type Step } from "../src/stack.ts";
import { readStack, syncStock, type Stack } from "../src/stock.ts";

const ENV = { ...process.env, GIT_AUTHOR_NAME: "t", GIT_AUTHOR_EMAIL: "t@example.com", GIT_COMMITTER_NAME: "t", GIT_COMMITTER_EMAIL: "t@example.com",
  GIT_CONFIG_GLOBAL: "/dev/null", GIT_CONFIG_SYSTEM: "/dev/null", GIT_EDITOR: "true" };
Object.assign(process.env, ENV);   // the code under test runs git too
const git = (cwd: string, ...args: string[]) => execFileSync("git", ["-C", cwd, ...args], { encoding: "utf8", env: ENV, stdio: ["ignore", "pipe", "pipe"] }).trim();
const manifest = (id: string, version: string) => JSON.stringify({ schema: 3, id, name: id, version, summary: "test", platforms: { zv902: "1.0.1600" }, sdk: "^1.0.0", build: { preload: { src: ["main.c"] } } });

function commit(repo: string, files: Record<string, string | null>, message: string, tag?: string): string {
  for (const [name, text] of Object.entries(files)) {
    if (text === null) rmSync(join(repo, name));
    else { mkdirSync(join(repo, name, ".."), { recursive: true }); writeFileSync(join(repo, name), text); }
  }
  git(repo, "add", "-A");
  git(repo, "commit", "-q", "-m", message);
  if (tag) git(repo, "tag", tag);
  return git(repo, "rev-parse", "HEAD");
}

/** upstream platform (one core module), a sounds mod repository at v1.0.0, and a work clone one commit ahead that pins it */
function world() {
  const base = tmpDir("stack-");
  const upstream = join(base, "upstream"), mod = join(base, "mod-sounds"), work = join(base, "work");
  for (const d of [upstream, mod]) { mkdirSync(d); git(d, "init", "-q", "-b", "main"); }
  commit(upstream, { "device/core/menu/mod.json": JSON.stringify({ schema: 2, id: "core.menu", name: "Menu", version: "1.0.0", summary: "core", build: { preload: { src: ["main.c"] } } }),
    "README": "one\n", ".gitignore": "mods-external/\nout/\nstack.local.json\n" }, "upstream: start");
  const v1 = commit(mod, { "mod.json": manifest("sounds", "1.0.0"), "main.c": "" }, "sounds 1.0.0", "v1.0.0");
  git(base, "clone", "-q", upstream, work);
  const stack: Stack = { upstream: { url: upstream, branch: "main" }, verify: ["test ! -e BROKEN"],
    mods: { sounds: { url: mod, track: "release", ref: "v1.0.0", rev: v1 } } };
  commit(work, { "stack.json": JSON.stringify(stack, null, 2) + "\n", "OURS": "fork work\n" }, "ours: the fork's change");
  const verifyMod = async (_root: string, dir: string) => { if (existsSync(join(dir, "BROKEN"))) throw new Error("BROKEN is here"); };
  const run = (opts = {}) => refresh(work, { verifyMod, ...opts });
  const step = (steps: Step[], what: string) => steps.find((s) => s.what.startsWith(what))!;
  return { base, upstream, mod, work, v1, run, step, head: () => git(work, "rev-parse", "HEAD"), version: () => JSON.parse(readFileSync(join(work, "mods-external/sounds/mod.json"), "utf8")).version as string };
}

test("the build gets the pinned stock mod; a second sync does nothing", () => {
  const w = world();
  assert.deepEqual(selectBuildMods(w.work, {}).map(({ manifest: m }) => [m.id, m.version]), [["core.menu", "1.0.0"], ["sounds", "1.0.0"]]);
  assert.equal(git(join(w.work, "mods-external/sounds"), "rev-parse", "HEAD"), w.v1);
  const inode = lstatSync(join(w.work, "mods-external/sounds")).ino;
  const lines: string[] = [];
  assert.deepEqual(syncStock(w.work, (s) => lines.push(s)).map((s) => s.state), ["stock"]);
  assert.deepEqual(lines, []);
  assert.equal(lstatSync(join(w.work, "mods-external/sounds")).ino, inode);
  assert.equal(git(w.work, "status", "--porcelain"), "");
});

test("a pin that cannot be fetched fails the build instead of falling back to the tracked copy", () => {
  const w = world();
  const stack = readStack(w.work)!;
  stack.mods.sounds.rev = "0".repeat(40);
  writeFileSync(join(w.work, "stack.json"), JSON.stringify(stack));
  assert.throws(() => selectBuildMods(w.work, {}), /stock sounds v1\.0\.0: cannot check out 0{40}/);
  assert.ok(!existsSync(join(w.work, "mods-external/sounds")));
});

test("a local checkout wins over stock, by symlink or under another name, and is never written", () => {
  const w = world();
  const local = join(w.base, "sounds-grade");
  git(w.base, "clone", "-q", w.mod, local);
  writeFileSync(join(local, "mod.json"), manifest("sounds", "1.0.0-dg.1"));   // uncommitted work in the sibling checkout
  syncStock(w.work, () => {});

  assert.match(use(w.work, "sounds", local), /mods-external\/sounds -> \.\.\/\.\.\/sounds-grade/);
  assert.equal(readlinkSync(join(w.work, "mods-external/sounds")), "../../sounds-grade");
  assert.deepEqual(selectBuildMods(w.work, {}).map(({ manifest: m }) => m.version), ["1.0.0", "1.0.0-dg.1"]);
  assert.equal(git(local, "status", "--porcelain"), "M mod.json");
  assert.deepEqual(syncStock(w.work, () => {}).map((s) => s.state), ["local"]);

  assert.equal(use(w.work, "sounds", null), "sounds: stock v1.0.0");
  assert.equal(w.version(), "1.0.0");
  assert.equal(git(local, "status", "--porcelain"), "M mod.json");

  // a checkout dropped in under another name: the unchanged stock one steps aside, no duplicate id
  git(w.base, "clone", "-q", local, join(w.work, "mods-external/my-sounds"));
  assert.deepEqual(syncStock(w.work, () => {}).map((s) => [s.state, s.dir]), [["local", join(w.work, "mods-external/my-sounds")]]);
  assert.ok(!existsSync(join(w.work, "mods-external/sounds")));
  assert.throws(() => use(w.work, "nope", local), /holds mod sounds, not nope/);
  assert.throws(() => use(w.work, "sounds", w.upstream), /no mod\.json, not sounds/);
});

test("a symlinked checkout is named as used, a dangling one fails naming stack pick", () => {
  const w = world();
  const local = join(w.base, "sounds-grade");
  git(w.base, "clone", "-q", w.mod, local);
  mkdirSync(join(w.work, "mods-external"), { recursive: true });
  symlinkSync("../../sounds-grade", join(w.work, "mods-external/sounds"));
  const lines: string[] = [];
  assert.deepEqual(syncStock(w.work, (s) => lines.push(s)).map((s) => s.state), ["local"]);
  assert.match(lines.join("\n"), /local checkout mods-external\/sounds is used, not stock v1\.0\.0; a symlink of your own: tg dev stack pick sounds local <dir>/);
  unlinkSync(join(w.work, "mods-external/sounds"));
  symlinkSync("../../gone", join(w.work, "mods-external/sounds"));
  assert.throws(() => syncStock(w.work, () => {}), /\(a symlink to \.\.\/\.\.\/gone, dangling\) is in the way of stock sounds.*stack pick sounds local <dir>/);
});

test("a stock checkout changed by hand is left alone, also by use", () => {
  const w = world();
  syncStock(w.work, () => {});
  writeFileSync(join(w.work, "mods-external/sounds/main.c"), "int edited;\n");
  const lines: string[] = [];
  assert.deepEqual(syncStock(w.work, (s) => lines.push(s)).map((s) => s.state), ["modified"]);
  assert.match(lines.join("\n"), /changed by hand and is left alone/);
  assert.throws(() => use(w.work, "sounds", w.mod), /not an unchanged stock checkout/);
  assert.equal(readFileSync(join(w.work, "mods-external/sounds/main.c"), "utf8"), "int edited;\n");
});

test("a contract header the build regenerated does not hold a stock checkout at its old pin", () => {
  const w = world();
  const v2 = commit(w.mod, { "gen/tg_sounds_contract.h": "/* GENERATED by `./tg dev build` */\n", "mod.json": manifest("sounds", "1.1.0") }, "sounds 1.1.0", "v1.1.0");
  const v3 = commit(w.mod, { "mod.json": manifest("sounds", "1.2.0") }, "sounds 1.2.0", "v1.2.0");
  const pin = (rev: string) => { const s = readStack(w.work)!; s.mods.sounds.rev = rev; writeFileSync(join(w.work, "stack.json"), JSON.stringify(s)); };
  pin(v2);
  syncStock(w.work, () => {});
  const header = join(w.work, "mods-external/sounds/gen/tg_sounds_contract.h");
  writeFileSync(header, "/* GENERATED by `tg dev build` */\n");
  assert.deepEqual(syncStock(w.work, () => {}).map((s) => s.state), ["stock"]);
  assert.match(readFileSync(header, "utf8"), /`tg dev build`/, "the build's header stays: no checkout for it alone");
  pin(v3);
  assert.deepEqual(syncStock(w.work, () => {}).map((s) => s.state), ["stock"]);
  assert.equal(w.version(), "1.2.0");
});

test("a verb's --help prints the help and does not run the verb", () => {
  const r = spawnSync(process.execPath, ["bin/tg.js", "dev", "stack", "off", "sounds-never", "--help"], { cwd: join(import.meta.dirname, "../../.."), encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /tg dev stack refresh \[--dry-run\]/);
  assert.doesNotMatch(r.stdout, /left out of a try/);
});

test("refresh moves a stock mod to the newest release and commits the pin; again is a no-op", async () => {
  const w = world();
  syncStock(w.work, () => {});
  assert.deepEqual((await w.run()).map((s) => s.result), ["current", "current"]);
  const before = w.head();

  commit(w.mod, { "mod.json": manifest("sounds", "1.0.1") }, "sounds 1.0.1", "v1.0.1");
  const v2 = commit(w.mod, { "mod.json": manifest("sounds", "1.1.0") }, "sounds 1.1.0", "v1.1.0");
  commit(w.mod, { "mod.json": manifest("sounds", "2.0.0-rc.1") }, "not a release", "v2.0.0-rc.1");   // main moves on, untagged work too
  assert.deepEqual((await w.run({ dryRun: true })).map((s) => s.result), ["current", "pending"]);
  assert.equal(w.head(), before);

  const s = w.step(await w.run(), "mod sounds");
  assert.deepEqual([s.result, s.from, s.to], ["updated", "v1.0.0", "v1.1.0"]);
  assert.deepEqual(readStack(w.work)!.mods.sounds, { url: w.mod, track: "release", ref: "v1.1.0", rev: v2 });
  assert.equal(w.version(), "1.1.0");
  assert.equal(git(w.work, "log", "-1", "--format=%s"), "mods: update stock sounds");
  assert.equal(git(w.work, "show", "--name-only", "--format=", "HEAD"), "stack.json");
  assert.equal(git(w.work, "status", "--porcelain"), "");

  const after = w.head();
  assert.deepEqual((await w.run()).map((s) => s.result), ["current", "current"]);
  assert.equal(w.head(), after);
});

test("a mod's own script makes the assets it does not commit, for the check and for the build", async () => {
  const w = world();
  const v2 = commit(w.mod, { "mod.json": manifest("sounds", "1.1.0"), ".gitignore": "made\n",
    "make.ts": 'import { writeFileSync } from "node:fs";\nconst text: string = "made";\nwriteFileSync("made", text);\n' }, "sounds 1.1.0", "v1.1.0");
  const stack = readStack(w.work)!;
  stack.mods.sounds.make = "make.ts";
  commit(w.work, { "stack.json": JSON.stringify(stack, null, 2) + "\n" }, "ours: sounds makes its assets");
  const verifyMod = async (_root: string, dir: string) => { assert.equal(readFileSync(join(dir, "made"), "utf8"), "made"); };
  assert.equal(w.step(await w.run({ verifyMod }), "mod sounds").result, "updated");
  assert.deepEqual([readStack(w.work)!.mods.sounds.make, readStack(w.work)!.mods.sounds.rev], ["make.ts", v2]);
  assert.equal(readFileSync(join(w.work, "mods-external/sounds/made"), "utf8"), "made");
  assert.deepEqual(syncStock(w.work, () => {}).map((s) => s.state), ["stock"]);
});

test("a release that does not build leaves the pin, the commit and the checkout as they were", async () => {
  const w = world();
  syncStock(w.work, () => {});
  const before = w.head();
  commit(w.mod, { "mod.json": manifest("sounds", "1.1.0"), "BROKEN": "" }, "sounds 1.1.0", "v1.1.0");
  for (let i = 0; i < 2; i++) {
    const s = w.step(await w.run(), "mod sounds");
    assert.deepEqual([s.result, s.from, s.to], ["kept", "v1.0.0", "v1.1.0"]);
    assert.match(s.detail!, /BROKEN is here/);
    assert.equal(w.head(), before);
    assert.equal(readStack(w.work)!.mods.sounds.rev, w.v1);
    assert.equal(w.version(), "1.0.0");
    assert.equal(git(w.work, "status", "--porcelain"), "");
    assert.ok(!existsSync(join(w.work, "out/stack/sounds-" + git(w.mod, "rev-parse", "--short=8", "HEAD"))));
  }
  commit(w.mod, { "mod.json": manifest("sounds", "1.1.1"), "BROKEN": null }, "sounds 1.1.1", "v1.1.1");
  assert.equal(w.step(await w.run(), "mod sounds").result, "updated");
  assert.equal(w.version(), "1.1.1");
});

test("a mod under a local checkout still gets its pin moved, and the checkout stays", async () => {
  const w = world();
  const local = join(w.base, "sounds-grade");
  git(w.base, "clone", "-q", w.mod, local);
  use(w.work, "sounds", local);
  commit(w.mod, { "mod.json": manifest("sounds", "1.1.0") }, "sounds 1.1.0", "v1.1.0");
  assert.equal(w.step(await w.run(), "mod sounds").result, "updated");
  assert.equal(readStack(w.work)!.mods.sounds.ref, "v1.1.0");
  assert.equal(readlinkSync(join(w.work, "mods-external/sounds")), "../../sounds-grade");
  assert.equal(w.version(), "1.0.0");   // the local checkout's, untouched
});

test("refresh rebases onto upstream's main; again is a no-op", async () => {
  const w = world();
  const up = commit(w.upstream, { "README": "one\ntwo\n" }, "upstream: more");
  const s = w.step(await w.run(), "base");
  assert.deepEqual([s.result, s.to], ["updated", up]);
  assert.equal(git(w.work, "log", "--format=%s"), "ours: the fork's change\nupstream: more\nupstream: start");
  assert.equal(git(w.work, "rev-parse", "--abbrev-ref", "HEAD"), "main");
  const after = w.head();
  assert.deepEqual((await w.run()).map((s) => s.result), ["current", "current"]);
  assert.equal(w.head(), after);
});

test("a conflict or a failed verify leaves the branch where it was, twice over", async () => {
  const w = world();
  const before = w.head();
  commit(w.upstream, { "OURS": "upstream wrote this too\n" }, "upstream: clash");
  for (let i = 0; i < 2; i++) {
    const s = w.step(await w.run(), "base");
    assert.equal(s.result, "kept");
    assert.match(s.detail!, /conflict at \w+ ours: the fork's change in OURS/);
    assert.equal(w.head(), before);
    assert.equal(git(w.work, "status", "--porcelain"), "");
    assert.ok(!existsSync(join(w.work, ".git/rebase-merge")));
    assert.equal(git(w.work, "rev-parse", "--abbrev-ref", "HEAD"), "main");
  }

  const v = world();
  const head = v.head();
  commit(v.upstream, { "BROKEN": "" }, "upstream: breaks the build");
  for (let i = 0; i < 2; i++) {
    const s = v.step(await v.run(), "base");
    assert.equal(s.result, "kept");
    assert.match(s.detail!, /test ! -e BROKEN failed after the rebase/);
    const candidate = /rebased commits are ([0-9a-f]{40})/.exec(s.detail!)![1];
    assert.equal(git(v.work, "log", "-1", "--format=%s", candidate), "ours: the fork's change");
    assert.equal(v.head(), head);
    assert.ok(!existsSync(join(v.work, "BROKEN")));
  }
  commit(v.upstream, { "BROKEN": null }, "upstream: fixed");
  assert.equal(v.step(await v.run(), "base").result, "updated");
});

test("refresh keeps what a merge's author changed while resolving it, and the history ends up linear", async () => {
  const w = world();
  commit(w.work, { "c.txt": "x\n" }, "ours: c");
  const base = w.head();
  git(w.work, "checkout", "-q", "-b", "side");
  commit(w.work, { "b.txt": "b\n" }, "side: b");
  git(w.work, "checkout", "-q", "main");
  commit(w.work, { "a.txt": "a\n" }, "ours: a");
  git(w.work, "merge", "-q", "--no-ff", "--no-commit", "side");
  writeFileSync(join(w.work, "c.txt"), "fixed\n");
  git(w.work, "add", "c.txt");
  git(w.work, "commit", "-q", "-m", "ours: merge side, fix c");
  commit(w.work, { "c.txt": "fixed again\n" }, "ours: after the merge");
  const tree = git(w.work, "rev-parse", "HEAD^{tree}");
  assert.equal(git(w.work, "rev-list", "--merges", `${base}..HEAD`).split("\n").length, 1);
  const up = commit(w.upstream, { "README": "one\ntwo\n" }, "upstream: more");
  const s = w.step(await w.run(), "base");
  assert.equal(s.result, "updated", s.detail);
  assert.equal(git(w.work, "merge-base", "HEAD", up), up);
  assert.equal(git(w.work, "rev-list", "--merges", `${up}..HEAD`), "");
  assert.equal(readFileSync(join(w.work, "c.txt"), "utf8"), "fixed again\n");
  assert.equal(git(w.work, "diff", "--name-only", `${tree}`, "HEAD^{tree}"), "README", "only upstream's change differs from the old tip");
  assert.ok(!existsSync(join(w.work, "out/stack/rebase")), "the scratch worktree is gone");
  assert.equal(git(w.work, "status", "--porcelain"), "");
});

test("refresh --manual leaves a conflict stopped in a scratch worktree and the branch where it was", async () => {
  const w = world();
  const before = w.head();
  const up = commit(w.upstream, { "OURS": "upstream wrote this too\n" }, "upstream: clash");
  const s = w.step(await w.run({ manual: true }), "base");
  assert.equal(s.result, "kept");
  const wt = join(w.work, "out/stack/rebase");
  assert.match(s.detail!, /conflict at \w+ ours: the fork's change in OURS/);
  assert.ok(s.detail!.includes(wt));
  assert.match(s.detail!, /rebase --continue/);
  assert.equal(w.head(), before);
  assert.equal(git(w.work, "status", "--porcelain"), "");
  assert.ok(existsSync(join(git(wt, "rev-parse", "--absolute-git-dir"), "rebase-merge")));
  assert.equal(git(wt, "diff", "--name-only", "--diff-filter=U"), "OURS");
  assert.match(w.step(await w.run({ manual: true }), "base").detail!, /already stopped/, "a stopped rebase is not thrown away");

  writeFileSync(join(wt, "OURS"), "both\n");
  git(wt, "add", "OURS");
  git(wt, "-c", "rerere.enabled=true", "-c", "core.editor=true", "rebase", "--continue");
  assert.equal(git(wt, "merge-base", "HEAD", up), up);
  assert.equal(w.head(), before, "moving the branch is the user's step");
});

test("refresh refuses a tree with uncommitted changes and commits generated headers after a rebase", async () => {
  const w = world();
  writeFileSync(join(w.work, "OURS"), "edited\n");
  await assert.rejects(w.run(), /uncommitted changes/);
  await w.run({ dryRun: true });
  git(w.work, "checkout", "-q", "OURS");

  // the verify step (the build) rewrites a contract header: that is committed, anything else is not accepted
  commit(w.work, { "device/sdk/tg_contract.h": "old\n", "stack.json": JSON.stringify({ ...readStack(w.work)!, verify: ["echo new > device/sdk/tg_contract.h"] }) }, "ours: header");
  commit(w.upstream, { "README": "one\ntwo\n" }, "upstream: more");
  assert.equal(w.step(await w.run(), "base").result, "updated");
  assert.equal(git(w.work, "log", "-1", "--format=%s"), "sdk: regenerate the contract headers");
  assert.equal(git(w.work, "status", "--porcelain"), "");

  commit(w.work, { "stack.json": JSON.stringify({ ...readStack(w.work)!, verify: ["echo stray > README"] }) }, "ours: verify writes elsewhere");
  const head = w.head();
  commit(w.upstream, { "NEW": "" }, "upstream: again");
  const s = w.step(await w.run(), "base");
  assert.equal(s.result, "kept");
  assert.match(s.detail!, /verify changed tracked files: README/);
  assert.equal(w.head(), head);
  assert.equal(git(w.work, "status", "--porcelain"), "");
});

test("refresh --local moves a branch pin to the branch in the mod's checkout, unpushed, and says to push it first", async () => {
  const w = world();
  const stack = readStack(w.work)!;
  stack.mods.sounds = { url: w.mod, track: "main", ref: "main", rev: w.v1 };
  commit(w.work, { "stack.json": JSON.stringify(stack, null, 2) + "\n" }, "ours: pin the branch");
  const checkout = join(w.base, "sounds-checkout");
  git(w.base, "clone", "-q", w.mod, checkout);
  const mine = commit(checkout, { "mod.json": manifest("sounds", "1.1.0") }, "sounds 1.1.0, not pushed");
  writeFileSync(join(w.work, "stack.publish.json"), JSON.stringify({ tracks: { sounds: { repo: checkout } } }));
  writeFileSync(join(w.work, ".git/info/exclude"), "stack.publish.json\n");
  assert.equal(w.step(await w.run({ base: false }), "mod sounds").result, "current", "without --local the fork decides");
  const s = w.step(await w.run({ base: false, local: true }), "mod sounds");
  assert.equal(s.result, "updated");
  assert.equal(readStack(w.work)!.mods.sounds.rev, mine);
  assert.match(s.detail!, new RegExp(`not on the fork's main yet: tg dev stack push sounds local ${checkout.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")} before the platform`));
  assert.equal(w.version(), "1.1.0");
});
