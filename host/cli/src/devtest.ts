// tg dev test: the platform's host tests, natively where all of them can run here
// (Linux with a C compiler), else in the container of host/dev/Dockerfile, which only provides
// the environment (Node, pnpm, gcc, git). Natively elsewhere, the tests that need Linux or a C compiler
// are reported as skipped (host/testing.ts).
import { spawnSync } from "node:child_process";
import { chmodSync, cpSync, existsSync, lstatSync, mkdirSync, readdirSync, readFileSync, realpathSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { isAbsolute, join, normalize, relative, resolve, sep } from "node:path";
import { Option } from "commander";
import { TEST_COPY_MARK } from "./build.ts";
import { act, dev, ROOT } from "./registry.ts";

const IMAGE = "tinkerglass-dev";
const STORE = "tinkerglass-dev-pnpm-store";   // volume: pnpm's package store, kept between runs
const BRIDGE_TESTS = "mods/pcdisplay/bridge/tests/run.sh";

const ok = (cmd: string, args: string[], timeout?: number) =>
  spawnSync(cmd, args, { stdio: "ignore", timeout }).status === 0;
const run = (cmd: string, args: string[], shell = false) =>
  spawnSync(cmd, args, { cwd: ROOT, stdio: "inherit", shell }).status ?? 1;

/** Linux with a C compiler: every test runs natively. */
export const nativeComplete = () => process.platform === "linux" && ok("cc", ["--version"]);

/** A container runtime whose engine answers (Docker Desktop can hang when its engine is stuck). */
export function containerRuntime(): string | null {
  for (const rt of ["docker", "podman"]) {
    // an engine that answers prints its version; a broken one may exit 0 with an error on stderr.
    // `version --format {{.Server.Version}}` is the same for both (podman's `info` has no .ServerVersion)
    const r = spawnSync(rt, ["version", "--format", "{{.Server.Version}}"], { encoding: "utf8", timeout: 10_000 });
    if (r.status === 0 && /^\d/.test(r.stdout.trim())) return rt;
  }
  return null;
}

/** Why no runtime answers: installed but its engine is stopped or stuck, or none installed. */
export function noRuntimeReason(): string {
  const installed = ["docker", "podman"].filter((rt) => ok(rt, ["--version"], 10_000));
  if (!installed.length) return "neither docker nor podman is installed";
  return `${installed.join(" and ")} installed, but its engine does not answer (no reply within 10 s, or an error): `
    + "start it, or restart it if it seems to run (Docker Desktop: Troubleshoot → Restart, or quit and start it)";
}

function native(): number {
  // npm comes with Node and runs the same script `pnpm test` does; on Windows it is npm.cmd,
  // which only a shell starts
  const code = run("npm run --silent test", [], true);
  if (process.platform !== "linux" || !ok("gcc", ["--version"])) {
    process.stderr.write(`(skipped ${BRIDGE_TESTS}: needs Linux and gcc; tg dev test --container runs it)\n`);
    return code;
  }
  return run("bash", [BRIDGE_TESTS]) || code;
}

function container(): number {
  const rt = containerRuntime();
  if (!rt) throw new Error(`no container for the tests that need Linux and a C compiler: ${noRuntimeReason()}. `
    + "tg dev test --native runs the rest (those are reported as skipped)");
  // pnpm at package.json's version ("pnpm@12.23.0" is also what npm installs)
  const pnpm = String(JSON.parse(readFileSync(join(ROOT, "package.json"), "utf8")).packageManager ?? "pnpm").split("+")[0];
  const built = run(rt, ["build", "--quiet", "--build-arg", `PNPM=${pnpm}`, "--tag", IMAGE, join(ROOT, "host/dev")]);
  if (built !== 0) return built;
  // the checkout read-only; the tests run in a copy, so nothing in it changes and this machine's
  // node_modules never meet the container's
  const script = [
    "mkdir /work && cd /src",
    "tar --exclude=./node_modules --exclude=./out --exclude=./.git -cf - . | tar -xf - -C /work",
    "cd /work && pnpm install --frozen-lockfile --store-dir /pnpm-store --reporter=silent",
    "pnpm test",
    `bash ${BRIDGE_TESTS}`,
  ].join(" && ");
  return run(rt, ["run", "--rm", "--tmpfs", "/tmp:exec,mode=1777", "--volume", `${ROOT}:/src:ro`, "--volume", `${STORE}:/pnpm-store`, IMAGE, "sh", "-c", script]);
}

const exists = (p: string) => { try { lstatSync(p); return true; } catch { return false; } };

// the id names a directory, so only an external mod's id (contract/mod.schema.json) is taken
function modId(dir: string): string | null {
  let id: unknown;
  try { id = (JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { id?: unknown }).id; } catch { return null; }
  if (typeof id !== "string" || !/^[a-z][a-z0-9_]{1,31}$/.test(id)) return null;
  return id;
}

function testFiles(dir: string): string[] {
  return readdirSync(dir, { withFileTypes: true }).flatMap((e) => {
    if (e.isDirectory()) return testFiles(join(dir, e.name));
    return e.name.endsWith(".test.ts") ? [join(dir, e.name)] : [];
  });
}

/** Runs `run` with a copy of the mod checkout `dir` at `root`/mods-external/<id>, where its tests' imports of
 *  ../../../host reach this tree; node resolves a symlink to its real path, which breaks those imports.
 *  Whatever was at mods-external/<id> is put back afterwards, also when `run` throws. */
export function withModCopy<T>(root: string, dir: string, run: (modDir: string) => T): T {
  const id = modId(resolve(dir));
  if (!id) throw new Error(`${dir} has no mod.json with a valid id: name a mod checkout`);
  // cpSync copies a symlink as a symlink
  const src = realpathSync(dir);
  const ext = join(root, "mods-external");
  if (existsSync(join(ext, "mod.json"))) throw new Error("mods-external is itself a mod checkout: tests of another mod cannot be placed in it");
  if (exists(ext) && realpathSync(ext) !== join(realpathSync(root), "mods-external")) throw new Error("mods-external links out of this tree: a copy there could not import this tree's host/; make it a directory");
  const out = join(root, "out"), lock = join(out, `.dev-test-mod-${id}.lock`);
  // taken before mods-external/<id> is looked at, so two runs for one id cannot both pass the checks below
  mkdirSync(out, { recursive: true });
  try { mkdirSync(lock); } catch (e) {
    if ((e as NodeJS.ErrnoException).code !== "EEXIST") throw e;
    throw new Error(`${relative(root, lock)} is held by another run, running or interrupted: delete it once none runs, then try again`);
  }
  try { return copyIn(root, src, id, dir, lock, run); } finally { rmSync(lock, { recursive: true, force: true }); }
}

function copyIn<T>(root: string, src: string, id: string, dir: string, lock: string, run: (modDir: string) => T): T {
  const ext = join(root, "mods-external"), dest = join(ext, id);
  const aside = join(root, "out", `.dev-test-mod-${id}`);
  if (exists(aside)) throw new Error(`${relative(root, aside)} is left by an interrupted run: put it back as ${relative(root, dest)} (or delete it), then try again`);
  if (exists(join(dest, TEST_COPY_MARK))) throw new Error(`${relative(root, dest)} is the copy of another run, running or interrupted: delete it once none runs, then try again`);
  if (exists(dest) && !lstatSync(dest).isSymbolicLink() && realpathSync(dest) === src) throw new Error(`${dir} is mods-external/${id} itself: run its tests with tsx directly`);
  mkdirSync(ext, { recursive: true });
  // Publish the marker with the directory: even an interrupted run must not look like a checkout.
  const ready = join(lock, "ready");
  mkdirSync(ready);
  writeFileSync(join(ready, TEST_COPY_MARK), "");
  const had = exists(dest);
  if (had) renameSync(dest, aside);
  let published = false;
  try {
    renameSync(ready, dest);
    published = true;
    cpSync(src, dest, {
      recursive: true, verbatimSymlinks: true,
      filter: (from) => from !== join(src, TEST_COPY_MARK) && !/(^|[\\/])(\.git|node_modules)$/.test(from),
    });
    return run(dest);
  } finally {
    if (published) removeCopy(dest, ready, had ? aside : null);
    if (had) renameSync(aside, dest);
  }
}

// cpSync keeps a directory's mode, and rmSync cannot empty a 0555 one; symlinks are not followed
function writable(dir: string): void {
  const st = lstatSync(dir);
  // chmod follows a link: a copy swapped for a link must not open up what it points to
  if (st.isSymbolicLink()) return;
  chmodSync(dir, (st.mode & 0o7777) | 0o700);
  for (const e of readdirSync(dir, { withFileTypes: true })) if (e.isDirectory()) writable(join(dir, e.name));
}

/** The copy goes, or what was there before stays put aside and the error says where. */
function removeCopy(dest: string, ready: string, aside: string | null): void {
  try {
    if (!exists(dest)) return;
    if (!lstatSync(dest).isSymbolicLink() && !exists(join(dest, TEST_COPY_MARK))) throw new Error("test copy marker missing");
    writable(dest);
    // Recursive removal can delete the marker before mod.json. Leave discovery first.
    renameSync(dest, ready);
    rmSync(ready, { recursive: true, force: true });
  } catch (e) {
    const kept = aside ? `; what was there before is kept in ${aside}` : "";
    throw new Error(`cannot remove the copy ${dest} (${(e as Error).message})${kept}`);
  }
}

function modTests(dir: string, only: string[]): number {
  // ../other/a.test.ts would run another checkout's test and pass for this one's
  const outside = only.find((f) => isAbsolute(f) || normalize(f).split(sep)[0] === "..");
  if (outside) throw new Error(`${outside} is not inside the checkout: name test files relative to it`);
  return withModCopy(ROOT, dir, (modDir) => {
    const files = (only.length ? only.map((f) => join(modDir, f)) : testFiles(modDir)).map((f) => relative(ROOT, f));
    if (!files.length) throw new Error(`${dir} has no *.test.ts files`);
    return run(process.execPath, ["--import=tsx", "--test", "--test-force-exit", "--import=./host/leftovers.ts", ...files]);
  });
}

dev.command("test").description("every host test: natively on Linux with a C compiler, else in the container (host/dev/Dockerfile; docker or podman); with --mod, one mod checkout's tests")
  .argument("[files...]", "with --mod: the checkout's test files to run, relative to it (default: every *.test.ts)")
  .addOption(new Option("--native", "run here regardless (what needs Linux or a C compiler is skipped)").conflicts("container"))
  .addOption(new Option("--container", "run in the container").conflicts(["native", "mod"]))
  .addOption(new Option("--mod <checkout>", "run this mod checkout's tests on this machine, from a copy at mods-external/<id>; what was there comes back").conflicts("container"))
  .action(act<{ native?: boolean; container?: boolean; mod?: string }>(({ opts, args }) => {
    if (opts.mod) return modTests(opts.mod, args);
    if (args.length) throw new Error("test files are named together with --mod <checkout>");
    if (opts.native) return native();
    if (opts.container || !nativeComplete()) return container();
    return native();
  }));
