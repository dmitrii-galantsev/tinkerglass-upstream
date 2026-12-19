// tg dev stack tracks/apply/sync/squash/release against throwaway repositories; gh, curl and tg are stand-ins.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { tmpDir } from "../../leftovers.ts";
import { applyBranch, releaseMod, squash, syncMod, tracks, type Exec } from "../src/stack-publish.ts";
import { exec as realExec } from "../src/stack-publish.ts";

const ENV = { ...process.env, GIT_AUTHOR_NAME: "t", GIT_AUTHOR_EMAIL: "t@example.com", GIT_COMMITTER_NAME: "t", GIT_COMMITTER_EMAIL: "t@example.com",
  GIT_CONFIG_GLOBAL: "/dev/null", GIT_CONFIG_SYSTEM: "/dev/null" };
Object.assign(process.env, ENV);
const git = (cwd: string, ...args: string[]) => execFileSync("git", ["-C", cwd, ...args], { encoding: "utf8", env: ENV, stdio: ["ignore", "pipe", "pipe"] }).trim();
function commit(repo: string, files: Record<string, string | null>, message: string): string {
  for (const [name, text] of Object.entries(files)) {
    if (text === null) rmSync(join(repo, name));
    else { mkdirSync(join(repo, name, ".."), { recursive: true }); writeFileSync(join(repo, name), text); }
  }
  git(repo, "add", "-A");
  git(repo, "commit", "-q", "--allow-empty", "-m", message);
  return git(repo, "rev-parse", "HEAD");
}
const manifest = (version: string, pretty = true) => JSON.stringify({ schema: 3, id: "cast", name: "Cast", version, summary: "s", platforms: { zv902: "1.0.1600" } }, null, pretty ? 2 : undefined) + "\n";

/** an upstream owner and the owner's fork: platform work clone, a fork platform, a mod repo (fork) with a release tag, the mod in the tree */
function world() {
  const base = tmpDir("stackpub-");
  const up = join(base, "up"), own = join(base, "own");
  mkdirSync(up); mkdirSync(own);
  const work = join(base, "work"), modRepo = join(base, "cast-checkout"), modFork = join(own, "tinkerglass-mod-cast");
  for (const d of [work, modRepo]) { mkdirSync(d); git(d, "init", "-q", "-b", "main"); }
  git(base, "init", "-q", "--bare", "-b", "main", modFork);
  const v1 = commit(modRepo, { "mod.json": manifest("1.0.0"), "main.c": "one\n", "test/fork-only.test.ts": "x\n", "LICENSE": "L\n" }, "cast 1.0.0");
  git(modRepo, "tag", "v1.0.0");
  git(modRepo, "remote", "add", "fork", modFork);
  git(modRepo, "push", "-q", "fork", "main", "v1.0.0");
  const stack = { upstream: { url: join(up, "tinkerglass"), branch: "main" }, fork: join(own, "tinkerglass-upstream"), verify: [], mods: {} };
  commit(work, { "stack.json": JSON.stringify(stack, null, 2) + "\n", "mods/cast/mod.json": manifest("1.0.0", false), "mods/cast/main.c": "one\n",
    ".gitignore": "stack.publish.json\nmods-external/\nout/\n" }, "platform: start");
  writeFileSync(join(work, "stack.publish.json"), JSON.stringify({ tracks: { cast: { repo: modRepo, branch: "main" } } }));
  return { base, work, modRepo, modFork, v1, own };
}

test("apply picks only the commits this branch lacks, oldest first; a conflict leaves the branch as it was", () => {
  const w = world();
  git(w.work, "checkout", "-q", "-b", "feature");
  const a = commit(w.work, { "a.txt": "a\n" }, "a: add");
  const b = commit(w.work, { "b.txt": "b\n" }, "b: add");
  git(w.work, "checkout", "-q", "main");
  commit(w.work, { "m.txt": "m\n" }, "m: main moves on");
  git(w.work, "cherry-pick", a);
  const start = git(w.work, "rev-parse", "HEAD");
  const plan = applyBranch(w.work, "feature");
  assert.deepEqual(plan.map((s) => [s.sha, s.state]), [[a, "present"], [b, "pending"]]);
  assert.equal(git(w.work, "rev-parse", "HEAD"), start, "a plan changes nothing");
  const done = applyBranch(w.work, "feature", { confirm: true });
  assert.deepEqual(done.map((s) => s.state), ["present", "applied"]);
  assert.equal(readFileSync(join(w.work, "b.txt"), "utf8"), "b\n");

  git(w.work, "checkout", "-q", "-b", "clash", start);
  commit(w.work, { "b.txt": "other\n" }, "b: other");
  const before = git(w.work, "rev-parse", "HEAD");
  git(w.work, "checkout", "-q", "-b", "two", start);
  commit(w.work, { "c.txt": "c\n" }, "c: add");
  commit(w.work, { "b.txt": "mine\n" }, "b: mine");
  git(w.work, "checkout", "-q", "clash");
  const r = applyBranch(w.work, "two", { confirm: true });
  assert.deepEqual(r.map((s) => s.state), ["pending", "conflict"]);
  assert.deepEqual(r[1].files, ["b.txt"]);
  assert.equal(git(w.work, "rev-parse", "HEAD"), before);
  assert.equal(git(w.work, "status", "--porcelain", "--untracked-files=no"), "");
});

test("squash keeps the tree on its own base and the patch on a moved base; a conflict makes no branch", () => {
  const w = world();
  const base = git(w.work, "rev-parse", "HEAD");
  git(w.work, "checkout", "-q", "-b", "work");
  commit(w.work, { "x.txt": "1\n" }, "x: one");
  const tip = commit(w.work, { "x.txt": "2\n", "y.txt": "y\n" }, "x: two");
  git(w.work, "checkout", "-q", "main");
  assert.throws(() => squash(w.work, "work", "main"), /--message/);
  const r = squash(w.work, "work", "main", { message: "x: add x and y" });
  assert.equal(r.how, "tree"); assert.ok(r.equal);
  assert.equal(git(w.work, "rev-parse", "work-squash^{tree}"), git(w.work, "rev-parse", `${tip}^{tree}`));
  assert.equal(git(w.work, "rev-parse", "work-squash^"), base);

  commit(w.work, { "z.txt": "z\n" }, "z: moved base");
  const moved = squash(w.work, "work", "main", { message: "x: add x and y", name: "moved" });
  assert.equal(moved.how, "merge-tree"); assert.ok(moved.equal);
  assert.equal(git(w.work, "show", "moved:x.txt"), "2");
  assert.equal(git(w.work, "show", "moved:z.txt"), "z");

  commit(w.work, { "x.txt": "main's own\n" }, "x: clash");
  const c = squash(w.work, "work", "main", { message: "m", name: "clash" });
  assert.equal(c.equal, false); assert.match(c.detail!, /conflict/);
  assert.throws(() => git(w.work, "rev-parse", "--verify", "-q", "clash"));
});

test("sync brings the tree's copy to the fork's commit, keeps the tree's mod.json format and skips fork-only files", async () => {
  const w = world();
  const to = commit(w.modRepo, { "mod.json": manifest("1.1.0"), "main.c": "two\n", "test/fork-only.test.ts": "y\n", "LICENSE": "L2\n" }, "cast 1.1.0");
  const plan = await syncMod(w.work, "cast", { to });
  assert.deepEqual(plan.files.sort(), ["main.c", "mod.json"]);
  assert.equal(plan.manifest, "patched");
  assert.match(plan.detail ?? "", /test\/fork-only\.test\.ts/);
  assert.equal(git(w.work, "status", "--porcelain"), "", "a plan writes nothing");
  const done = await syncMod(w.work, "cast", { to, confirm: true });
  assert.ok(done.commit);
  assert.equal(readFileSync(join(w.work, "mods/cast/main.c"), "utf8"), "two\n");
  assert.equal(readFileSync(join(w.work, "mods/cast/mod.json"), "utf8"), manifest("1.0.0", false).replace("1.0.0", "1.1.0"));
  assert.ok(!existsSync(join(w.work, "mods/cast/LICENSE")));
  assert.match(git(w.work, "log", "-1", "--format=%s"), /^mods: sync Cast 1\.1\.0$/);
});

/** a gh stand-in: logs every call, keeps release assets in a directory */
function fakeGh(base: string, opts: { digest?: string } = {}) {
  const log = join(base, "gh.log"), store = join(base, "gh-store");
  mkdirSync(store, { recursive: true });
  const script = join(base, "gh");
  writeFileSync(script, `#!/bin/sh
echo "$*" >> ${log}
case "$*" in
  "auth token"*) echo tok;;
  *actions/permissions) echo '{"enabled":true,"allowed_actions":"all"}';;
  *"actions/workflows --jq"*) echo 7;;
  *releases/tags/*) ${opts.digest ? `echo sha256:${opts.digest}` : "exit 1"};;
  "release create"*) cp "$4" ${store}/;;
  "release download"*) for a; do last=$a; done; cp ${store}/tinkerglass-mod.zip "$last"/;;
esac
`);
  chmodSync(script, 0o755);
  process.env.TG_GH = script;
  return { calls: () => existsSync(log) ? readFileSync(log, "utf8").trim().split("\n") : [] };
}

test("release: a plan calls no gh write; with confirm Actions go off before the tag push and back after; an existing tag refuses", () => {
  const w = world();
  const zip = join(w.base, "cast.zip");
  writeFileSync(zip, "zipbytes");
  const gh = fakeGh(w.base);
  const to = commit(w.modRepo, { "mod.json": manifest("1.1.0") }, "cast 1.1.0");
  const plan = releaseMod(w.work, "cast", { zip, commit: to });
  assert.equal(plan.state, "ready"); assert.equal(plan.tag, "v1.1.0");
  assert.deepEqual(gh.calls(), []);
  const r = releaseMod(w.work, "cast", { zip, commit: to, confirm: true });
  const calls = gh.calls();
  const at = (re: RegExp) => calls.findIndex((c) => re.test(c));
  assert.ok(at(/workflows\/7\/disable/) >= 0 && at(/-F enabled=false/) > at(/workflows\/7\/disable/));
  assert.ok(at(/^release create v1\.1\.0/) > at(/-F enabled=false/));
  assert.ok(at(/-F enabled=true/) > at(/^release download/));
  assert.ok(at(/workflows\/7\/enable/) > at(/-F enabled=true/));
  assert.equal(git(w.modFork, "rev-parse", "v1.1.0^{commit}"), to);
  assert.ok(r.result!.includes("asset downloaded back: identical"), r.result!.join("\n"));
  // a tag that exists at another commit: the version was not bumped
  const later = commit(w.modRepo, { "main.c": "three\n" }, "cast: change without a bump");
  assert.equal(releaseMod(w.work, "cast", { zip, commit: later }).state, "refused");
  delete process.env.TG_GH;
});

test("tracks flags an unpushed checkout, a version that was not bumped, and a release asset that differs from the site", () => {
  const w = world();
  commit(w.modRepo, { "main.c": "changed, same version\n" }, "cast: change");
  git(w.modRepo, "push", "-q", "fork", "main");
  commit(w.modRepo, { "main.c": "local only\n" }, "cast: local");
  git(w.modRepo, "fetch", "-q", "fork");
  writeFileSync(join(w.work, "stack.publish.json"), JSON.stringify({ tracks: { cast: { repo: w.modRepo, branch: "main" } }, site: { url: "https://site.example" } }));
  const x: Exec = (cmd, args, opts) => {
    if (cmd === "curl") return args.at(-1)!.endsWith("SHA256SUMS") ? { code: 0, out: "aaaa  mods/cast.zip\nbbbb  core-bundle.zip", err: "" }
      : { code: 0, out: `<title>TinkerGlass 0.5.0-dev-12345678 files</title><tr><td><a href="mods/cast.zip">Cast</a></td><td>1.0.0</td></tr>`, err: "" };
    if (args.includes("api")) return { code: 0, out: "sha256:cccc", err: "" };
    return realExec(cmd, args, opts);
  };
  const rows = tracks(w.work, { exec: x, fetch: false });
  const cast = rows.find((r) => r.id === "cast")!;
  assert.equal(cast.kind, "tree"); assert.equal(cast.version, "1.0.0"); assert.equal(cast.tag, "v1.0.0");
  assert.ok(cast.flags.includes("unpushed"), cast.flags.join());
  assert.ok(cast.flags.includes("version not bumped"), cast.flags.join());
  assert.ok(cast.flags.includes("asset differs from site"), cast.flags.join());
  const plat = rows.find((r) => r.kind === "platform")!;
  assert.ok(plat.flags.includes("site serves 12345678"), plat.flags.join());
});
