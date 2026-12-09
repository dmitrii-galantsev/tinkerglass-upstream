// Test processes that outlive their test. `pnpm test` preloads this module into every test file's
// process (--import), which makes that process the owner: one fresh temp base for everything
// `tmpDir` creates, in TG_TEST_RUN, which every child inherits, and the check at exit. A process
// is this run's when its initial environment holds that marker; a test root narrows that to the
// processes whose command line or environment (TG_ROOT and friends) name the root. A process that
// imports this module without the preload and inherits a marker (a forked helper) shares that
// base and leaves the check to its owner. The process check reads /proc, so it runs on Linux
// only; elsewhere only the temp directories are removed.
import type { ChildProcess } from "node:child_process";
import { once } from "node:events";
import { mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, writeSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { isMainThread } from "node:worker_threads";

// fork() passes execArgv on, and the cwd-relative --import fails in a child with another cwd; the
// inherited marker is all a child needs. A Worker gets the preload from Node itself, and with
// SHARE_ENV would replace the file's marker: only the main thread owns.
const preload = process.execArgv.findIndex(
  (a) => a.startsWith("--import=") && resolve(a.slice(9)) === import.meta.filename,
);
if (preload >= 0) process.execArgv.splice(preload, 1);
const inherited = preload >= 0 && isMainThread ? undefined : process.env.TG_TEST_RUN;
// Canonical, because processes see the resolved path when TMPDIR is a symlink. The short name
// keeps unix socket paths under test roots inside sun_path.
const base = inherited ?? realpathSync(mkdtempSync(join(tmpdir(), "tgt-")));
process.env.TG_TEST_RUN = base;
const marker = `\0TG_TEST_RUN=${base}\0`;

/** A fresh temp directory inside this process's base (`prefix` plus random suffix). */
export function tmpDir(prefix: string): string {
  return mkdtempSync(join(base, prefix));
}

/** `alive`: still running after `reap` (it could not signal it, or it did not die). */
export interface Leftover {
  pid: number;
  cmd: string;
  alive?: true;
}

const text = (pid: number, file: string) => {
  try {
    return readFileSync(`/proc/${pid}/${file}`, "utf8");
  } catch {
    return "";
  }
};

/** This run's live processes (zombies excepted) other than this one that name `under`. */
export function leftovers(under: string = base): Leftover[] {
  if (process.platform !== "linux") return [];
  const names = (s: string) => s.includes(`${under}/`) || s.includes(`${under}\0`);
  const found: Leftover[] = [];
  for (const name of readdirSync("/proc")) {
    const pid = Number(name);
    if (!Number.isInteger(pid) || pid === process.pid) continue;
    const stat = /^\d+ \(.*\) (\S) (\d+)/s.exec(text(pid, "stat"));
    if (stat === null || stat[1] === "Z") continue;
    const env = `\0${text(pid, "environ")}`;
    if (!env.includes(marker)) continue;
    const cmd = `${text(pid, "cmdline")}\0`;
    // tsx's esbuild service: the loader starts it when it first needs it, so it may inherit the
    // marker; it ends with this process. Where its binary is depends on the install, its
    // arguments do not.
    if (Number(stat[2]) === process.pid && /\0--service=[^\0]*\0--ping\0*$/.test(cmd)) continue;
    if (names(cmd) || names(env)) found.push({ pid, cmd: cmd.replace(/\0+/g, " ").trim() });
  }
  return found;
}

const wait = (ms: number) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);

/** Kill what `leftovers(under)` finds: SIGTERM, up to 1 s, then SIGKILL for up to 1 s more.
 *  Returns everything any scan found; what is still running is `alive`. */
export function reap(under: string = base): Leftover[] {
  const seen = new Map<number, Leftover>();
  let last: Leftover[] = [];
  const scan = () => {
    last = leftovers(under);
    for (const p of last) if (!seen.has(p.pid)) seen.set(p.pid, p);
    return last;
  };
  // A process that forks after /proc was listed and exits before it was read hides its child
  // from that scan; the next one sees the child.
  const settled = () => scan().length === 0 && (wait(20), scan().length === 0);
  if (settled()) return [];
  const signal = (sig: NodeJS.Signals, list: Leftover[]) => {
    for (const p of list) {
      try {
        process.kill(p.pid, sig);
      } catch {
        /* gone, or not ours to signal */
      }
    }
  };
  signal("SIGTERM", last);
  for (let t = 0; t < 1000 && !settled(); t += 20) wait(20);
  for (let i = 0; i < 50 && last.length > 0; i++) {
    signal("SIGKILL", last);
    wait(20);
    settled();
  }
  const alive = new Set(last.map((p) => p.pid));
  return [...seen.values()].map((p) => (alive.has(p.pid) ? { ...p, alive: true } : p));
}

export const describeLeftovers = (list: Leftover[]) =>
  list.map((p) => `${p.pid}${p.alive ? " (still running)" : ""} ${p.cmd}`).join("\n  ");

/** SIGKILL each child and wait up to 5 s for its exit, so the check at exit does not find it still
 *  dying. */
export async function killAll(children: Iterable<ChildProcess | undefined>): Promise<void> {
  await Promise.all(
    [...children].map(async (c) => {
      if (c?.pid === undefined || c.exitCode !== null || c.signalCode !== null) return;
      const gone = once(c, "exit").then(() => true);
      c.kill("SIGKILL");
      if (!(await Promise.race([gone, delay(5000, false, { ref: false })])))
        throw new Error(`pid ${c.pid} did not exit 5 s after SIGKILL`);
    }),
  );
}

// At exit, anything of this run still alive fails the test file: the pids and command lines go to
// stderr, the processes are killed and the exit code is 1. A forgotten child keeps Node's event
// loop alive, so the test script runs with --test-force-exit to get here once the tests are done.
// The base stays when something could not be stopped: it may still be using it. stderr is a
// non-blocking pipe to the test runner, so the report is written synchronously and to the end,
// unless the pipe takes nothing for 2 s.
if (inherited === undefined)
  process.on("exit", () => {
    const left = reap();
    if (left.length === 0) return rmSync(base, { recursive: true, force: true });
    if (!process.exitCode) process.exitCode = 1;
    let report = `\nprocesses left running by the tests (${left.length}):\n  ${describeLeftovers(left)}\n`;
    if (left.some((p) => p.alive)) report += `could not stop all of them; kept ${base}\n`;
    else rmSync(base, { recursive: true, force: true });
    const bytes = Buffer.from(report);
    for (let at = 0, progress = Date.now(); at < bytes.length && Date.now() - progress < 2000;) {
      try {
        at += writeSync(2, bytes, at);
        progress = Date.now();
      } catch (e) {
        if ((e as NodeJS.ErrnoException).code !== "EAGAIN") throw e;
        wait(5);
      }
    }
  });
