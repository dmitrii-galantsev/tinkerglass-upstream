import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { chmodSync, existsSync, lstatSync, mkdirSync, readFileSync, readlinkSync, renameSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { basename, join } from "node:path";
import { test } from "node:test";
import { containerRuntime, withModCopy } from "../src/devtest.ts";
import { localBuildModDirs } from "../src/build.ts";
import { run } from "../src/registry.ts";
import { tmpDir } from "../../leftovers.ts";

test("container detection checks the engine version for podman", { skip: process.platform === "win32" }, () => {
  const dir = tmpDir("tg-container-test-");
  const path = process.env.PATH;
  try {
    const podman = join(dir, "podman");
    writeFileSync(podman, `#!/bin/sh
[ "$1" = version ] && [ "$2" = --format ] && [ "$3" = '{{.Server.Version}}' ] || exit 1
echo 5.8.8
`);
    chmodSync(podman, 0o755);
    process.env.PATH = dir;
    assert.equal(containerRuntime(), "podman");
    writeFileSync(podman, "#!/bin/sh\necho 'engine unavailable' >&2\nexit 1\n");
    assert.equal(containerRuntime(), null);
  } finally {
    if (path === undefined) delete process.env.PATH;
    else process.env.PATH = path;
    rmSync(dir, { recursive: true, force: true });
  }
});

function mod(dir: string, id: string) {
  mkdirSync(join(dir, "test"), { recursive: true });
  mkdirSync(join(dir, ".git"), { recursive: true });
  mkdirSync(join(dir, "node_modules/x"), { recursive: true });
  writeFileSync(join(dir, "mod.json"), JSON.stringify({ id }));
  writeFileSync(join(dir, "test/a.test.ts"), "");
  writeFileSync(join(dir, ".git/HEAD"), "ref");
}

test("tg dev test --mod refuses --container before looking for a checkout, and test files need --mod", async () => {
  const said: string[] = [];
  const code = await run(["dev", "test", "--mod=missing", "--container"], (human) => { said.push(human); });
  assert.equal(code, 1);
  assert.match(said.join("\n"), /--container.*--mod/);
  said.length = 0;
  assert.equal(await run(["dev", "test", "a.test.ts"], (human) => { said.push(human); }), 1);
  assert.match(said.join("\n"), /--mod <checkout>/);
});

test("tg dev test --mod refuses test files outside the checkout", async () => {
  const src = tmpDir("tg-modtest-src-");
  mod(src, "tg_outside");
  for (const file of ["../other/a.test.ts", "test/../../other/a.test.ts", join(src, "test/a.test.ts")]) {
    const said: string[] = [];
    assert.equal(await run(["dev", "test", `--mod=${src}`, file], (human) => { said.push(human); }), 1);
    assert.match(said.join("\n"), /not inside the checkout/);
  }
});

test("tg dev test --mod keeps relative fixture links inside the copy", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  mod(src, "foo");
  writeFileSync(join(src, "data"), "original");
  symlinkSync("../data", join(src, "test/link"));
  withModCopy(root, src, (d) => {
    writeFileSync(join(d, "test/link"), "updated");
    assert.equal(readFileSync(join(d, "data"), "utf8"), "updated");
  });
  assert.equal(readFileSync(join(src, "data"), "utf8"), "original");
});

test("local builds ignore active and interrupted test copies", () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const other = join(root, "mods-external/bar");
  mod(src, "foo");
  mod(other, "bar");
  withModCopy(root, src, () => assert.deepEqual(localBuildModDirs(root), [other]));
  const leftover = join(root, "mods-external/foo");
  mod(leftover, "foo");
  writeFileSync(join(leftover, ".tg-dev-test-copy"), "");
  assert.deepEqual(localBuildModDirs(root), [other]);
});

test("tg dev test --mod leaves a replacement checkout and the saved original alone", () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const dest = join(root, "mods-external/foo");
  mod(src, "foo");
  mod(dest, "foo");
  assert.throws(() => withModCopy(root, src, (d) => {
    renameSync(d, join(root, "moved"));
    mod(d, "foo");
    writeFileSync(join(d, "replacement"), "mine");
  }), /kept in .*\.dev-test-mod-foo$/);
  assert.equal(readFileSync(join(dest, "replacement"), "utf8"), "mine");
  assert.ok(existsSync(join(root, "out/.dev-test-mod-foo/mod.json")));
});

test("tg dev test --mod puts a real copy at mods-external/<id> and puts back a symlink, a checkout or nothing", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("tg-modtest-root-");
  const other = tmpDir("tg-modtest-other-");
  const src = tmpDir("tg-modtest-src-");
  mod(src, "foo");
  mod(other, "foo");
  const ext = join(root, "mods-external");
  const during: { link: boolean; git: boolean; modules: boolean; files: boolean }[] = [];
  const probe = (d: string) => {
    during.push({ link: lstatSync(d).isSymbolicLink(), git: existsSync(join(d, ".git")), modules: existsSync(join(d, "node_modules")), files: existsSync(join(d, "test/a.test.ts")) });
    return 7;
  };
  // a symlink was there
  mkdirSync(ext, { recursive: true });
  symlinkSync(other, join(ext, "foo"));
  assert.equal(withModCopy(root, src, probe), 7);
  assert.equal(lstatSync(join(ext, "foo")).isSymbolicLink(), true);
  assert.equal(readlinkSync(join(ext, "foo")), other);
  // a checkout with a file of its own, and a run that throws
  unlinkSync(join(ext, "foo"));
  mkdirSync(join(ext, "foo"));
  writeFileSync(join(ext, "foo/mod.json"), '{"id":"foo"}');
  writeFileSync(join(ext, "foo/mine"), "1");
  assert.throws(() => withModCopy(root, src, () => { throw new Error("boom"); }), /boom/);
  assert.equal(readFileSync(join(ext, "foo/mine"), "utf8"), "1");
  // nothing was there
  rmSync(join(ext, "foo"), { recursive: true });
  withModCopy(root, src, probe);
  assert.equal(existsSync(join(ext, "foo")), false);
  assert.deepEqual(during, [
    { link: false, git: false, modules: false, files: true },
    { link: false, git: false, modules: false, files: true },
  ]);
  assert.throws(() => withModCopy(root, other + "/nope", probe), /no mod\.json/);
  // an interrupted earlier run is not overwritten
  mkdirSync(join(root, "out/.dev-test-mod-foo"), { recursive: true });
  assert.throws(() => withModCopy(root, src, probe), /interrupted run/);
  // mods-external that is one mod's checkout would hide the copy from the build
  rmSync(join(root, "out"), { recursive: true });
  writeFileSync(join(ext, "mod.json"), '{"id":"bar"}');
  assert.throws(() => withModCopy(root, src, probe), /itself a mod checkout/);
});

test("tg dev test --mod copies through a symlinked checkout, refuses a path as id and a second run", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const ext = join(root, "mods-external");
  mod(src, "foo");
  const link = join(tmpDir("tg-modtest-link-"), "foo");
  symlinkSync(src, link);
  const kinds: string[] = [];
  withModCopy(root, link, (d) => { kinds.push(lstatSync(d).isSymbolicLink() ? "link" : "dir"); kinds.push(String(existsSync(join(d, "test/a.test.ts")))); });
  assert.deepEqual(kinds, ["dir", "true"]);
  // a second run for the same id while the first one's copy is in place, from nothing and from a checkout
  assert.throws(() => withModCopy(root, src, () => withModCopy(root, src, () => 0)), /another run/);
  assert.equal(existsSync(join(ext, "foo")), false);
  mkdirSync(join(ext, "foo"));
  writeFileSync(join(ext, "foo/mine"), "1");
  assert.throws(() => withModCopy(root, src, () => withModCopy(root, src, () => 0)), /another run/);
  assert.equal(readFileSync(join(ext, "foo/mine"), "utf8"), "1");
  rmSync(join(ext, "foo"), { recursive: true });
  // an id that is a path would place the copy outside mods-external
  const victim = `${root}-victim`;
  mkdirSync(victim);
  writeFileSync(join(victim, "mine"), "1");
  writeFileSync(join(src, "mod.json"), JSON.stringify({ id: `../../${basename(victim)}` }));
  assert.throws(() => withModCopy(root, src, () => 0), /valid id/);
  assert.equal(readFileSync(join(victim, "mine"), "utf8"), "1");
  rmSync(victim, { recursive: true });
});

test("tg dev test --mod removes a copy with read-only directories and puts the checkout back", { skip: process.platform === "win32" || process.getuid?.() === 0 }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const ext = join(root, "mods-external");
  mod(src, "foo");
  mkdirSync(join(src, "fixture"));
  writeFileSync(join(src, "fixture/data"), "x");
  chmodSync(join(src, "fixture"), 0o555);
  mkdirSync(join(ext, "foo"), { recursive: true });
  writeFileSync(join(ext, "foo/mine"), "1");
  try {
    assert.equal(withModCopy(root, src, (d) => lstatSync(join(d, "fixture")).mode & 0o777), 0o555);
    assert.equal(readFileSync(join(ext, "foo/mine"), "utf8"), "1");
    assert.equal(existsSync(join(root, "out/.dev-test-mod-foo")), false);
  } finally { chmodSync(join(src, "fixture"), 0o755); }
});

test("tg dev test --mod: a copy swapped for a link goes as a link; the directory it names keeps its mode", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const target = tmpDir("tg-modtest-target-");
  mod(src, "foo");
  chmodSync(target, 0o700);
  withModCopy(root, src, (d) => { rmSync(d, { recursive: true }); symlinkSync(target, d); });
  assert.equal(lstatSync(target).mode & 0o7777, 0o700);
  assert.equal(existsSync(join(root, "mods-external/foo")), false);
});

test("tg dev test --mod: a copy it cannot remove names the put-aside original only when there was one", { skip: process.platform === "win32" || process.getuid?.() === 0 }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const ext = join(root, "mods-external");
  mod(src, "foo");
  // The copy cannot leave a read-only mods-external.
  const stuck = () => chmodSync(ext, 0o555);
  try {
    assert.throws(() => withModCopy(root, src, stuck), (e: Error) => /cannot remove the copy/.test(e.message) && !/kept in/.test(e.message));
    assert.equal(existsSync(join(root, "out/.dev-test-mod-foo")), false);
    chmodSync(ext, 0o755);
    rmSync(join(ext, "foo"), { recursive: true });
    mkdirSync(join(ext, "foo"));
    writeFileSync(join(ext, "foo/mine"), "1");
    assert.throws(() => withModCopy(root, src, stuck), /kept in .*\.dev-test-mod-foo$/);
    assert.equal(readFileSync(join(root, "out/.dev-test-mod-foo/mine"), "utf8"), "1");
  } finally { chmodSync(ext, 0o755); }
});

test("tg dev test --mod: two runs started at once for one id, one runs and one refuses; the checkout comes back", { skip: process.platform === "win32" }, async () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const ext = join(root, "mods-external");
  mod(src, "foo");
  mkdirSync(join(ext, "foo"), { recursive: true });
  writeFileSync(join(ext, "foo/mine"), "1");
  const scratch = tmpDir("tg-modtest-script-");
  const script = join(scratch, "run.ts"), release = join(scratch, "release");
  // the run that gets in stays in until the other one has tried: however late either starts, they overlap
  writeFileSync(script, `import { existsSync } from "node:fs";
import { withModCopy } from ${JSON.stringify(new URL("../src/devtest.ts", import.meta.url).pathname)};
const hold = () => {
  console.log("in");
  const end = Date.now() + Number(process.argv[4]);
  while (!existsSync(${JSON.stringify(release)})) {
    if (Date.now() >= end) throw new Error("timed out waiting for the competing run");
    Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 10);
  }
};
try { withModCopy(process.argv[2], process.argv[3], hold); console.log("ran"); }
catch (e) { console.log((e as Error).message); }
`);
  let inside = 0;
  const start = (timeout = 30000) => new Promise<string>((done) => {
    const c = spawn(process.execPath, ["--import=tsx", script, root, src, String(timeout)], { stdio: ["ignore", "pipe", "inherit"] });
    let out = "", entered = false;
    c.stdout.on("data", (d) => {
      out += d;
      if (entered || !/^in$/m.test(out)) return;
      entered = true;
      // both inside: the lock let both in, and the asserts below say so
      if (++inside === 2) writeFileSync(release, "");
    });
    c.on("close", () => { writeFileSync(release, ""); done(out.trim().split("\n").pop()!); });
  });
  assert.match(await start(0), /timed out/);
  unlinkSync(release);
  inside = 0;
  const results = await Promise.all([start(), start()]);
  assert.equal(results.filter((r) => r === "ran").length, 1, results.join(" | "));
  assert.equal(results.filter((r) => /held by another run/.test(r)).length, 1, results.join(" | "));
  assert.equal(readFileSync(join(ext, "foo/mine"), "utf8"), "1");
  assert.equal(existsSync(join(root, "out/.dev-test-mod-foo")), false);
  assert.equal(existsSync(join(root, "out/.dev-test-mod-foo.lock")), false);
});

test("tg dev test --mod refuses, before any change, while another run holds the id and when mods-external is outside the tree", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("tg-modtest-root-");
  const src = tmpDir("tg-modtest-src-");
  const ext = join(root, "mods-external");
  mod(src, "foo");
  // another run that has passed its checks but not yet moved mods-external/foo aside holds the lock
  mkdirSync(join(ext, "foo"), { recursive: true });
  writeFileSync(join(ext, "foo/mine"), "1");
  mkdirSync(join(root, "out/.dev-test-mod-foo.lock"), { recursive: true });
  assert.throws(() => withModCopy(root, src, () => 0), /held by another run/);
  assert.equal(readFileSync(join(ext, "foo/mine"), "utf8"), "1");
  assert.equal(existsSync(join(root, "out/.dev-test-mod-foo")), false);
  assert.equal(existsSync(join(root, "out/.dev-test-mod-foo.lock")), true);
  // a run releases the lock when it ends
  rmSync(join(root, "out/.dev-test-mod-foo.lock"), { recursive: true });
  assert.equal(withModCopy(root, src, () => 3), 3);
  assert.equal(existsSync(join(root, "out/.dev-test-mod-foo.lock")), false);
  // node imports a test from its real path, which would be outside this tree
  const elsewhere = tmpDir("tg-modtest-elsewhere-");
  rmSync(ext, { recursive: true });
  symlinkSync(elsewhere, ext);
  assert.throws(() => withModCopy(root, src, () => 0), /links out of this tree/);
  assert.equal(existsSync(join(elsewhere, "foo")), false);
});
