// Test processes that outlive their test. Every temp directory a test creates goes through
// `tmpDir`, under one per-process base, so "belongs to this run" is a path prefix: a process counts
// when its command line or its environment (TG_ROOT and friends) mentions the base.
import { mkdtempSync, readdirSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

let base: string | undefined;
const runBase = () => (base ??= mkdtempSync(join(tmpdir(), "tg-test-")));

/** A fresh temp directory inside this process's base (`prefix` plus random suffix). */
export function tmpDir(prefix: string): string {
  return mkdtempSync(join(runBase(), prefix));
}

export interface Leftover { pid: number; cmd: string }

const text = (pid: number, file: string) => {
  try { return readFileSync(`/proc/${pid}/${file}`, "latin1"); } catch { return ""; }
};

/** Live processes (zombies excepted) other than this one that mention `under`. */
export function leftovers(under: string = runBase()): Leftover[] {
  const found: Leftover[] = [];
  for (const name of readdirSync("/proc")) {
    const pid = Number(name);
    if (!Number.isInteger(pid) || pid === process.pid) continue;
    const stat = text(pid, "stat");
    if (stat === "" || /^\d+ \(.*\) Z/s.test(stat)) continue;
    const cmd = text(pid, "cmdline");
    if (cmd.includes(under) || text(pid, "environ").includes(under)) found.push({ pid, cmd: cmd.replace(/\0+/g, " ").trim() });
  }
  return found;
}

const wait = (ms: number) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);

/** Kill what `leftovers(under)` finds: SIGTERM, up to 1 s, then SIGKILL until none is left.
 *  Returns what was found first. */
export function reap(under: string = runBase()): Leftover[] {
  const first = leftovers(under);
  if (first.length === 0) return first;
  const signal = (sig: NodeJS.Signals, list: Leftover[]) => {
    for (const p of list) { try { process.kill(p.pid, sig); } catch { /* gone */ } }
  };
  signal("SIGTERM", first);
  for (let t = 0; t < 1000 && leftovers(under).length > 0; t += 20) wait(20);
  for (let i = 0; i < 50; i++) {
    const rest = leftovers(under);
    if (rest.length === 0) break;
    signal("SIGKILL", rest);
    wait(20);
  }
  return first;
}

export const describeLeftovers = (list: Leftover[]) => list.map((p) => `${p.pid} ${p.cmd}`).join("\n  ");

// At exit, anything of this run still alive fails the test file: the pids and command lines go to
// stderr, the processes are killed and the exit code is 1.
process.on("exit", () => {
  if (base === undefined) return;
  const left = reap();
  if (left.length > 0) {
    process.stderr.write(`\nprocesses left running by the tests (${left.length}):\n  ${describeLeftovers(left)}\n`);
    process.exitCode = 1;
  }
  rmSync(base, { recursive: true, force: true });
});
