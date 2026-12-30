// Sources, comparisons, picks and bumps of tg dev stack against throwaway repositories: an upstream
// owner (org/), the owner's forks (me/), and a worktree with a sibling checkout (ws/). gh and decide
// are stand-in scripts; nothing leaves the temp directory.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { tmpDir } from "../../leftovers.ts";
import { bumpAll, pick, refresh, status } from "../src/stack.ts";
import { assertOwn, bumpMod, diff, hint, hintSource, journal, platform, push, sources, undo } from "../src/stack-src.ts";
import { readLocal, readStack, syncStock, type Stack } from "../src/stock.ts";

const ENV = { ...process.env, GIT_AUTHOR_NAME: "t", GIT_AUTHOR_EMAIL: "t@example.com", GIT_COMMITTER_NAME: "t", GIT_COMMITTER_EMAIL: "t@example.com",
  GIT_CONFIG_GLOBAL: "/dev/null", GIT_CONFIG_SYSTEM: "/dev/null" };
Object.assign(process.env, ENV);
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
const script = (file: string, body: string) => { writeFileSync(file, `#!/bin/sh\n${body}\n`); chmodSync(file, 0o755); return file; };

function world() {
  const base = tmpDir("stacksrc-");
  const org = join(base, "org"), me = join(base, "me"), ws = join(base, "ws");
  const upstream = join(org, "platform"), mod = join(org, "tinkerglass-mod-sounds"), work = join(ws, "work"), grade = join(ws, "tinkerglass-mod-sounds-grade");
  const fork = join(me, "tinkerglass-mod-sounds"), platformFork = join(me, "platform");
  for (const d of [upstream, mod]) { mkdirSync(d, { recursive: true }); git(d, "init", "-q", "-b", "main"); }
  for (const d of [fork, platformFork]) { mkdirSync(d, { recursive: true }); git(d, "init", "-q", "--bare", "-b", "main"); }
  mkdirSync(ws);
  commit(upstream, { "device/core/menu/mod.json": JSON.stringify({ schema: 2, id: "core.menu", name: "Menu", version: "1.0.0", summary: "core", build: { preload: { src: ["main.c"] } } }),
    "README": "one\n", ".gitignore": "mods-external/\nout/\nstack.local.json\n" }, "upstream: start");
  const v1 = commit(mod, { "mod.json": manifest("sounds", "1.0.0"), "main.c": "int a;\n", "view/picture.c": "one\n" }, "sounds: 1.0.0", "v1.0.0");
  git(base, "clone", "-q", upstream, work);
  const stack: Stack = { upstream: { url: upstream, branch: "main" }, fork: platformFork, verify: ["test ! -e BROKEN"], mods: { sounds: { url: mod, track: "release", ref: "v1.0.0", rev: v1 } } };
  commit(work, { "stack.json": JSON.stringify(stack, null, 2) + "\n", "OURS": "fork work\n" }, "ours: the fork's change");
  // the owner's sibling checkout, on a branch with one commit, which is also on the fork
  git(base, "clone", "-q", mod, grade);
  git(grade, "checkout", "-q", "-b", "users/me/grade");
  const g1 = commit(grade, { "view/grade.c": "grade\n" }, "sounds: grade the picture\n\nThe picture was too dark on the bench.");
  git(grade, "push", "-q", fork, "main", "users/me/grade");
  const log = join(base, "calls.log");
  process.env.TG_GH = script(join(base, "gh"), `echo "gh $*" >> ${log}\ncase "$1 $2" in "pr list") cat ${join(base, "prs.json")};; *) exit 1;; esac`);
  process.env.TG_DECIDE = script(join(base, "decide"), `echo "decide" >> ${log}\ncat ${join(base, "answers.json")}`);
  writeFileSync(join(base, "prs.json"), "[]");
  writeFileSync(join(base, "answers.json"), JSON.stringify({ answers: { merged: { type: "noul", noul: 0.04 }, risk: { type: "score", legend: { 0: "low", 1: "medium", 2: "high" }, probabilities: { 0: 0.2, 1: 0.7, 2: 0.1 }, confidence: 0.5 },
    source: { type: "choice", choice: "local", probabilities: { stock: 0.3, local: 0.4, fork: 0.2, pr: 0.1 }, confidence: 0.1 } } }));
  const verify = async (_root: string, dir: string) => { if (existsSync(join(dir, "BROKEN"))) throw new Error("BROKEN is here"); };
  const calls = () => existsSync(log) ? readFileSync(log, "utf8").trim().split("\n") : [];
  return { base, upstream, mod, work, grade, fork, platformFork, v1, g1, verify, calls, prs: (list: object[]) => writeFileSync(join(base, "prs.json"), JSON.stringify(list)) };
}
const pr = (number: number, rev: string, checks: string[]) => ({ number, title: `PR ${number}`, body: "why this pull request exists", author: { login: "someone" }, headRefName: "topic", headRefOid: rev,
  headRepositoryOwner: { login: "someone" }, isDraft: false, updatedAt: "2026-12-17T00:00:00Z", url: `https://example.com/pull/${number}`, statusCheckRollup: checks.map((conclusion) => ({ conclusion })) });

test("sources lists releases, sibling checkouts, the fork's own branches and pull requests with their distance from upstream, reading only", () => {
  const w = world();
  commit(w.mod, { "mod.json": manifest("sounds", "1.1.0") }, "sounds: 1.1.0", "v1.1.0");
  git(w.mod, "checkout", "-q", "-b", "topic", w.v1);
  const p7 = commit(w.mod, { "main.c": "int a, b;\n" }, "sounds: a second voice");
  git(w.mod, "update-ref", "refs/pull/7/head", p7);
  git(w.mod, "checkout", "-q", "main");
  git(w.mod, "branch", "-D", "topic");
  w.prs([pr(7, p7, ["SUCCESS", "SKIPPED"]), pr(8, "f".repeat(40), ["FAILURE"])]);
  writeFileSync(join(w.grade, "scratch.txt"), "uncommitted\n");
  const refs = git(w.grade, "for-each-ref");

  const s = sources(w.work, "sounds");
  assert.deepEqual(s.tags.map((t) => t.ref), ["v1.1.0", "v1.0.0"]);
  assert.deepEqual(s.locals.map((l) => [l.name, l.branch, l.dirty, l.ahead, l.behind, l.version]), [["tinkerglass-mod-sounds-grade", "users/me/grade", true, 1, 1, "1.0.0"]]);
  assert.equal(s.fork, w.fork);
  assert.deepEqual(s.branches.map((b) => [b.name, b.rev, b.ahead, b.behind, b.checkout]), [["users/me/grade", w.g1, 1, 1, "tinkerglass-mod-sounds-grade"]], "the fork's copy of main is not a branch of the owner's");
  assert.deepEqual(s.prs.map((p) => [p.number, p.ci, p.ahead, p.behind, p.body]), [[7, "passing", 1, 1, "why this pull request exists"], [8, "failing", undefined, undefined, "why this pull request exists"]]);
  assert.equal(git(w.grade, "for-each-ref"), refs, "nothing was written into the owner's checkout");
  assert.equal(git(w.grade, "status", "--porcelain"), "?? scratch.txt");

  process.env.TG_GH = "/nonexistent/gh";
  const without = sources(w.work, "sounds");
  assert.match(without.prsError!, /ENOENT|nonexistent/);
  assert.equal(without.locals.length, 1, "without gh everything but the pull requests is still there");
});

test("diff says how: commits with their messages on each side, areas, what ours changes by directory, files both changed, patches already upstream", () => {
  const w = world();
  const same = commit(w.grade, { "main.c": "int a; /* fix */\n" }, "sounds: fix the first voice");
  git(w.mod, "fetch", "-q", w.grade, "users/me/grade");
  git(w.mod, "cherry-pick", "FETCH_HEAD");
  const up = commit(w.mod, { "view/picture.c": "two\n", "docs/x.md": "x\n" }, "docs: explain the picture");
  const mine = commit(w.grade, { "view/picture.c": "ours\n" }, "view: our picture");
  sources(w.work, "sounds");
  const d = diff(w.work, "sounds", mine, up);
  assert.deepEqual([d.ahead, d.behind], [3, 2]);
  assert.deepEqual(d.mine.map((c) => [c.subject, c.area, c.upstreamed]), [["view: our picture", "view", false], ["sounds: fix the first voice", "sounds", true], ["sounds: grade the picture", "sounds", false]]);
  assert.equal(d.mine[2].body, "The picture was too dark on the bench.");
  assert.equal(d.mine[1].sha, same);
  assert.deepEqual(d.incoming.map((c) => c.subject), ["docs: explain the picture", "sounds: fix the first voice"]);
  assert.deepEqual(d.areas, [{ area: "sounds", commits: 2 }, { area: "view", commits: 1 }]);
  assert.deepEqual(d.stat.dirs.map((x) => x.dir).sort(), ["main.c", "view/grade.c", "view/picture.c"]);
  assert.deepEqual(d.overlap.sort(), ["main.c", "view/picture.c"]);
  assert.throws(() => diff(w.work, "sounds", "HEAD", up), /two full commit ids/);
});

test("the decision model's hint is asked once per pair of commits, marks what it is unsure of, and its absence is only an error text", () => {
  const w = world();
  const up = commit(w.mod, { "docs/x.md": "x\n" }, "docs: more");
  sources(w.work, "sounds");
  const h = hint(w.work, "sounds", w.g1, up);
  assert.deepEqual(h, { merged: { p: 0.04, unsure: false }, risk: { label: "medium", p: 0.7, unsure: false } });
  assert.deepEqual(hint(w.work, "sounds", w.g1, up), h);
  assert.equal(w.calls().filter((c) => c === "decide").length, 1, "the second answer came from the cache");
  assert.deepEqual(hintSource(w.work, "sounds", sources(w.work, "sounds")), { choice: "local", p: 0.4, unsure: true });

  process.env.TG_DECIDE = script(join(w.base, "decide-down"), "echo 'decide: server unreachable' >&2; exit 4");
  const other = commit(w.mod, { "docs/y.md": "y\n" }, "docs: even more");
  sources(w.work, "sounds");
  assert.deepEqual(hint(w.work, "sounds", w.g1, other), { error: "decision model: decide: server unreachable" });
});

test("pick chooses a release, a pull request, a fork branch or the tracked copy on this machine only, and refresh follows a pick without committing", async () => {
  const w = world();
  const head = git(w.work, "rev-parse", "HEAD");
  commit(w.mod, { "mod.json": manifest("sounds", "1.1.0") }, "sounds: 1.1.0", "v1.1.0");
  git(w.mod, "checkout", "-q", "-b", "topic");
  const p7 = commit(w.mod, { "mod.json": manifest("sounds", "1.2.0-pr.7") }, "sounds: a pull request");
  git(w.mod, "update-ref", "refs/pull/7/head", p7);
  git(w.mod, "checkout", "-q", "main");
  const version = () => JSON.parse(readFileSync(join(w.work, "mods-external/sounds/mod.json"), "utf8")).version as string;
  const kind = async () => (await status(w.work)).mods.find((m) => m.id === "sounds")!.kind;

  assert.equal(pick(w.work, "sounds", { kind: "tag", ref: "v1.1.0" }), "sounds: release v1.1.0");
  assert.deepEqual([version(), await kind()], ["1.1.0", "tag"]);
  assert.equal(pick(w.work, "sounds", { kind: "pr", number: 7 }), "sounds: pull request #7");
  assert.deepEqual([version(), await kind()], ["1.2.0-pr.7", "pr"]);
  assert.deepEqual(readLocal(w.work).mods.sounds, { url: w.mod, track: "pr:7", ref: "#7", rev: p7 });
  assert.equal(git(w.work, "status", "--porcelain"), "", "a pick is not a change of the tree");

  // the pull request gets a commit: refresh moves the pick (verified) and commits nothing; the stock pin moves on its own
  git(w.mod, "checkout", "-q", "topic");
  const p7b = commit(w.mod, { "mod.json": manifest("sounds", "1.2.0-pr.7b") }, "sounds: review fixes");
  git(w.mod, "update-ref", "refs/pull/7/head", p7b);
  git(w.mod, "checkout", "-q", "main");
  const steps = await refresh(w.work, { base: false, verifyMod: w.verify });
  assert.deepEqual(steps.map((s) => [s.what, s.result]), [["mod sounds", "updated"], ["pick sounds", "updated"]]);
  assert.equal(readLocal(w.work).mods.sounds.rev, p7b);
  assert.equal(readStack(w.work)!.mods.sounds.ref, "v1.1.0");
  assert.equal(version(), "1.2.0-pr.7b");
  assert.equal(git(w.work, "rev-list", "--count", `${head}..HEAD`), "1", "only the stock pin was committed");

  assert.equal(pick(w.work, "sounds", { kind: "branch", url: w.fork, ref: "users/me/grade" }), "sounds: users/me/grade of the fork");
  assert.deepEqual([version(), await kind()], ["1.0.0", "branch"]);
  assert.throws(() => pick(w.work, "sounds", { kind: "branch", url: w.upstream, ref: "main" }), /neither upstream's repository of sounds nor the fork's/);
  assert.throws(() => pick(w.work, "sounds", { kind: "pr", number: 99 }), /no pull request 99/);
  assert.throws(() => pick(w.work, "sounds", { kind: "tree" }), /pinned in stack\.json/);
  assert.equal(readLocal(w.work).mods.sounds.track, "users/me/grade", "a refused pick leaves the last one");
  assert.equal(pick(w.work, "sounds", { kind: "release" }), "sounds: stock v1.1.0");
  assert.deepEqual([version(), await kind(), readLocal(w.work).mods.sounds], ["1.1.0", "release", undefined]);

  // a pick that goes away takes its checkout with it: the build must not keep using it
  pick(w.work, "sounds", { kind: "pr", number: 7 });
  const stack = readStack(w.work)!;
  writeFileSync(join(w.work, "stack.local.json"), JSON.stringify({ mods: {} }));
  writeFileSync(join(w.work, "stack.json"), JSON.stringify({ ...stack, mods: {} }));
  assert.deepEqual(syncStock(w.work, () => {}), []);
  assert.ok(!existsSync(join(w.work, "mods-external/sounds")));
});

test("a bump moves a clean checkout's branch only when the rebased result builds, keeps a backup, and undo takes it back", async () => {
  const w = world();
  const src = { local: w.grade };
  assert.deepEqual((await bumpMod(w.work, "sounds", src, w.verify)).result, "current");

  const up = commit(w.mod, { "docs/x.md": "x\n" }, "docs: more");
  writeFileSync(join(w.grade, "scratch.txt"), "uncommitted\n");
  assert.deepEqual(await bumpMod(w.work, "sounds", src, w.verify), { what: "sounds tinkerglass-mod-sounds-grade", result: "refused", detail: "it has uncommitted changes" });
  assert.equal(git(w.grade, "rev-parse", "HEAD"), w.g1);
  rmSync(join(w.grade, "scratch.txt"));

  const r = await bumpMod(w.work, "sounds", src, w.verify);
  assert.equal(r.result, "bumped");
  assert.equal(git(w.grade, "rev-parse", "HEAD"), r.after);
  assert.equal(git(w.grade, "merge-base", "HEAD", up), up, "it sits on upstream now");
  assert.equal(git(w.grade, "log", "-1", "--format=%s%n%an"), "sounds: grade the picture\nt");
  assert.equal(git(w.grade, "rev-parse", "--abbrev-ref", "HEAD"), "users/me/grade");
  assert.equal(git(w.grade, "status", "--porcelain"), "");
  const [entry] = journal(w.work);
  assert.deepEqual([entry.repo, entry.kind, entry.branch, entry.before, entry.after], ["sounds", "local", "users/me/grade", w.g1, r.after]);
  assert.match(entry.backup, /^refs\/stack-backup\/\d{8}-\d{6}\/users\/me\/grade$/);
  assert.equal(git(w.grade, "rev-parse", entry.backup), w.g1);
  assert.equal(git(w.fork, "rev-parse", "users/me/grade"), w.g1, "nothing was pushed");

  // undo: only a clean checkout still at the bumped commit
  const extra = commit(w.grade, { "more.c": "" }, "sounds: more");
  assert.throws(() => undo(w.work, entry.n), /no longer at the bumped commit/);
  git(w.grade, "reset", "-q", "--hard", r.after!);
  assert.match(undo(w.work, entry.n), /is back at/);
  assert.equal(git(w.grade, "rev-parse", "HEAD"), w.g1);
  assert.throws(() => undo(w.work, entry.n), /no bump 1 to undo/);
  assert.ok(extra);

  // detached: refused
  git(w.grade, "checkout", "-q", "--detach");
  assert.equal((await bumpMod(w.work, "sounds", src, w.verify)).detail, "it is on no branch (detached HEAD)");
});

test("a conflict or a result that does not build leaves the checkout exactly as it was, and no worktree behind", async () => {
  const w = world();
  commit(w.mod, { "view/grade.c": "upstream's own grade\n" }, "sounds: upstream grades too");
  for (let i = 0; i < 2; i++) {
    const r = await bumpMod(w.work, "sounds", { local: w.grade }, w.verify);
    assert.equal(r.result, "kept");
    assert.match(r.detail!, /conflict at \w+ sounds: grade the picture in view\/grade\.c/);
    assert.equal(git(w.grade, "rev-parse", "HEAD"), w.g1);
    assert.equal(git(w.grade, "status", "--porcelain"), "");
    assert.ok(!existsSync(join(w.work, "out/stack/bump/sounds")));
    assert.equal(git(join(w.work, "out/stack/repos/sounds.git"), "worktree", "list").split("\n").length, 1);
  }
  const v = world();
  commit(v.mod, { "BROKEN": "" }, "sounds: break the build");
  const r = await bumpMod(v.work, "sounds", { local: v.grade }, v.verify);
  assert.deepEqual([r.result, /does not build:\nBROKEN is here/.test(r.detail!)], ["kept", true]);
  assert.equal(git(v.grade, "rev-parse", "HEAD"), v.g1);
  assert.deepEqual(journal(v.work), []);
});

test("a fork branch is bumped apart from the fork and pushed only with the confirmed commit, under a lease; never to upstream", async () => {
  const w = world();
  commit(w.mod, { "docs/x.md": "x\n" }, "docs: more");
  const src = { fork: "users/me/grade" };
  assert.match((await bumpMod(w.work, "sounds", src, w.verify)).detail!, /checked out in tinkerglass-mod-sounds-grade: bump that checkout, then push it/);
  git(w.grade, "checkout", "-q", "main");

  pick(w.work, "sounds", { kind: "branch", url: w.fork, ref: "users/me/grade" });
  const r = await bumpMod(w.work, "sounds", src, w.verify);
  assert.deepEqual([r.result, r.detail], ["bumped", "prepared, not pushed"]);
  assert.equal(git(w.fork, "rev-parse", "users/me/grade"), w.g1, "the fork is untouched until the push");
  assert.throws(() => push(w.work, { id: "sounds", src }, w.g1), /not the confirmed/);
  assert.throws(() => push(w.work, { id: "sounds", src }, ""), /not the confirmed \(none\)/);

  assert.match(push(w.work, { id: "sounds", src }, r.after!), /users\/me\/grade on .*: \w{8} to \w{8}/);
  assert.equal(git(w.fork, "rev-parse", "users/me/grade"), r.after);
  assert.equal(readLocal(w.work).mods.sounds.rev, r.after, "the pick that follows the branch moved with it");
  assert.ok(journal(w.work)[0].pushed);
  assert.match(push(w.work, { id: "sounds", src }, r.after!), /already/);

  // undo of a pushed bump pushes the backup back, under a lease on the bumped commit
  assert.throws(() => undo(w.work, 1, r.after!), /not the confirmed/);
  assert.match(undo(w.work, 1, w.g1), /to \w{8}/);
  assert.equal(git(w.fork, "rev-parse", "users/me/grade"), w.g1);

  // someone else moves the fork's branch after a bump was prepared from it: the push refuses and their commit stays
  const r2 = await bumpMod(w.work, "sounds", src, w.verify);
  assert.equal(r2.result, "bumped");
  const scratch = join(w.base, "other");
  git(w.base, "clone", "-q", "-b", "users/me/grade", w.fork, scratch);
  const theirs = commit(scratch, { "theirs.c": "" }, "sounds: someone else");
  git(scratch, "push", "-q", "origin", "users/me/grade");
  assert.throws(() => push(w.work, { id: "sounds", src }, r2.after!), /moved since \(it holds \w{8}, not \w{8}\): not pushed, bump again/);
  assert.equal(git(w.fork, "rev-parse", "users/me/grade"), theirs);

  // the guard: only the fork's owner, never upstream's
  const stack = readStack(w.work)!;
  assert.throws(() => assertOwn(stack, w.mod), /is not a repository of/);
  assert.throws(() => assertOwn({ ...stack, fork: undefined }, w.fork), /names no "fork"/);
  assert.throws(() => assertOwn({ ...stack, fork: join(w.upstream, "..", "x") }, w.mod), /is not a repository of/, "a fork set to upstream's owner pushes nowhere");
  assertOwn({ ...stack, upstream: { url: "https://github.com/tinkerglass-org/tinkerglass", branch: "main" }, fork: "https://github.com/someone/tinkerglass-upstream" }, "https://github.com/someone/tinkerglass-mod-analog.git");
  assert.throws(() => assertOwn({ ...stack, upstream: { url: "https://github.com/tinkerglass-org/tinkerglass", branch: "main" }, fork: "https://github.com/someone/tinkerglass-upstream" },
    "https://github.com/tinkerglass-org/tinkerglass-mod-analog"), /not pushed/);
});

test("platform shows the worktree's branch against upstream and the fork; a push sends the confirmed commit to the fork", () => {
  const w = world();
  commit(w.upstream, { "README": "one\ntwo\n" }, "upstream: more");
  w.prs([pr(3, "a".repeat(40), [])]);
  const p = platform(w.work);
  assert.deepEqual(p.branches.map((b) => [b.branch, b.current, b.ahead, b.behind, b.dirty]), [["main", true, 1, 1, false]]);
  assert.deepEqual([p.fork, p.onFork], [w.platformFork, null]);
  assert.deepEqual(p.prs.map((x) => [x.number, x.ci]), [[3, "none"]]);
  const head = git(w.work, "rev-parse", "HEAD");
  assert.throws(() => push(w.work, "platform", "0".repeat(40)), /not the confirmed/);
  assert.match(push(w.work, "platform", head), /main on .*: new to \w{8}/);
  assert.equal(git(w.platformFork, "rev-parse", "main"), head);
  assert.equal(platform(w.work).onFork, head);
  assert.equal(git(w.upstream, "rev-parse", "main") === head, false);
});

test("bump all refreshes, then bumps each source of ours in use on its own: one conflict does not stop the rest", async () => {
  const w = world();
  // a second mod, linked from a sibling checkout that will conflict
  const other = join(w.base, "org/tinkerglass-mod-lights"), mine = join(w.base, "ws/tinkerglass-mod-lights-mine");
  mkdirSync(other);
  git(other, "init", "-q", "-b", "main");
  commit(other, { "mod.json": manifest("lights", "1.0.0"), "main.c": "one\n" }, "lights: 1.0.0", "v1.0.0");
  git(w.base, "clone", "-q", other, mine);
  git(mine, "checkout", "-q", "-b", "mine");
  const m1 = commit(mine, { "main.c": "ours\n" }, "lights: ours");
  commit(other, { "main.c": "theirs\n" }, "lights: theirs");
  mkdirSync(join(w.work, "mods-external"), { recursive: true });
  pick(w.work, "lights", { kind: "local", path: mine });
  pick(w.work, "sounds", { kind: "local", path: w.grade });
  commit(w.mod, { "docs/x.md": "x\n" }, "docs: more");
  const up = commit(w.upstream, { "README": "one\ntwo\n" }, "upstream: more");

  const r = await bumpAll(w.work, { verifyMod: w.verify });
  assert.deepEqual(r.steps.map((s) => [s.what, s.result]), [["base main", "updated"], ["mod sounds", "current"]]);
  assert.deepEqual(r.bumps.map((b) => [b.what, b.result]), [["lights tinkerglass-mod-lights-mine", "kept"], ["sounds tinkerglass-mod-sounds-grade", "bumped"]]);
  assert.equal(git(mine, "rev-parse", "HEAD"), m1);
  assert.equal(git(w.work, "merge-base", "HEAD", up), up);
  assert.deepEqual(journal(w.work).map((b) => b.kind), ["platform", "local"]);
  assert.match(git(w.work, "for-each-ref", "--format=%(refname)", "refs/stack-backup"), /^refs\/stack-backup\/\d{8}-\d{6}\/main$/);

  // a mod set to merge gets a merge commit instead
  const before = git(w.grade, "rev-parse", "HEAD");
  commit(w.mod, { "docs/y.md": "y\n" }, "docs: even more");
  writeFileSync(join(w.work, "stack.local.json"), JSON.stringify({ ...readLocal(w.work), merge: ["sounds"] }));
  const merged = await bumpMod(w.work, "sounds", { local: w.grade }, w.verify);
  assert.equal(merged.result, "bumped");
  assert.deepEqual(git(w.grade, "rev-list", "--parents", "-1", "HEAD").split(" ").length, 3);
  assert.equal(git(w.grade, "rev-parse", "HEAD^1"), before);
});
