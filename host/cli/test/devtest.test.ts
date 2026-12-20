import assert from "node:assert/strict";
import { chmodSync, existsSync, lstatSync, mkdirSync, readFileSync, readlinkSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { basename, join } from "node:path";
import { test } from "node:test";
import { containerRuntime, withModCopy } from "../src/devtest.ts";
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
