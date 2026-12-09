import assert from "node:assert/strict";
import { spawn, spawnSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { once } from "node:events";
import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { test } from "node:test";
import { leftovers, reap, tmpDir } from "./leftovers.ts";

test(
  "finds and reaps a process whose path has non-ASCII characters",
  { skip: process.platform !== "linux" },
  async () => {
    const dir = mkdtempSync(join(tmpdir(), "tg-é-"));
    const child = spawn("sleep", ["30"], { cwd: dir, env: { ...process.env, TG_ROOT: dir }, stdio: "ignore" });
    try {
      assert.deepEqual(
        leftovers(dir).map((p) => p.pid),
        [child.pid],
      );
      const gone = new Promise((ok) => child.once("exit", ok));
      assert.equal(reap(dir).length, 1);
      await gone;
      assert.deepEqual(leftovers(dir), []);
    } finally {
      child.kill("SIGKILL");
      rmSync(dir, { recursive: true, force: true });
    }
  },
);

test(
  "a process without this run's marker is left alone, even when it names the root",
  { skip: process.platform !== "linux" },
  () => {
    const dir = tmpDir("other-");
    const child = spawn("sleep", ["30"], { cwd: dir, env: { PATH: process.env.PATH, TG_ROOT: dir }, stdio: "ignore" });
    try {
      assert.deepEqual(leftovers(dir), []);
      assert.deepEqual(reap(dir), []);
    } finally {
      child.kill("SIGKILL");
    }
  },
);

test("the run base is canonical when TMPDIR is a symlink", { skip: process.platform !== "linux" }, () => {
  const dir = realpathSync(mkdtempSync(join(tmpdir(), "tg-link-")));
  const real = join(dir, "real");
  const link = join(dir, "link");
  try {
    mkdirSync(real);
    symlinkSync(real, link);
    const env: NodeJS.ProcessEnv = { ...process.env, TMPDIR: link };
    delete env.TG_TEST_RUN; // its own base, not this file's
    const out = spawnSync(
      process.execPath,
      [
        "--import",
        "tsx",
        "-e",
        `import("${join(import.meta.dirname, "leftovers.ts")}").then(m => { console.log(m.tmpDir("p-")); })`,
      ],
      { env, encoding: "utf8" },
    );
    assert.equal(out.status, 0, out.stderr);
    assert.ok(out.stdout.trim().startsWith(real + "/"), `${out.stdout.trim()} under ${real}`);
  } finally {
    // recursive rm lstats what it finds: the link goes, not what it points to
    rmSync(dir, { recursive: true, force: true });
  }
});

test(
  "a descendant that names no test path still counts: flock's command",
  { skip: process.platform !== "linux" },
  async () => {
    const lock = join(tmpDir("lock-"), "lock");
    const holder = spawn("flock", ["-x", lock, "sleep", "30"], { stdio: "ignore" });
    const sleeping = () => leftovers().filter((p) => p.cmd === "sleep 30");
    try {
      // flock forks its command: poll /proc until the real process shows up, there is no event for it
      for (let t = 0; t < 2000 && sleeping().length === 0; t += 20) await delay(20);
      const gone = once(holder, "exit");
      holder.kill("SIGKILL");
      await gone;
      assert.equal(sleeping().length, 1, "flock's child outlives it");
      reap();
      assert.deepEqual(leftovers(), []);
    } finally {
      holder.kill("SIGKILL");
      for (const p of sleeping()) process.kill(p.pid, "SIGKILL");
    }
  },
);

/** Runs `body` as a test file the way `pnpm test` does: its own suite, which inherits this file's
 *  marker. `body` leaves a `sleep 60` running and writes its pid to `pidFile`; the file must fail,
 *  naming it. */
function failsLeaving(body: (dir: string, pidFile: string) => string) {
  const repo = join(import.meta.dirname, "..");
  const flags = (
    JSON.parse(readFileSync(join(repo, "package.json"), "utf8")) as { scripts: { test: string } }
  ).scripts.test
    .split(" ")
    .filter((a) => a.startsWith("--"));
  const dir = tmpDir("forgets-");
  const pidFile = join(dir, "pid");
  const fixture = join(dir, "forgets.test.ts");
  writeFileSync(fixture, body(dir, pidFile));
  const env: NodeJS.ProcessEnv = { ...process.env, TG_FIXTURE: dir };
  delete env.NODE_TEST_CONTEXT;
  const run = spawnSync(join(repo, "node_modules/.bin/tsx"), [...flags, fixture], {
    cwd: repo,
    env,
    encoding: "utf8",
    timeout: 20000,
  });
  // NaN when the fixture never wrote it: the assertion below shows the inner run's output
  const pid = (() => {
    try {
      return Number(readFileSync(pidFile, "utf8"));
    } catch {
      return NaN;
    }
  })();
  try {
    assert.ok(Number.isInteger(pid) && pid > 0, `the fixture wrote its child's pid: ${run.stdout + run.stderr}`);
    assert.equal(run.status, 1, run.stdout + run.stderr);
    assert.match(run.stdout + run.stderr, /processes left running by the tests \(1\):\n {2}\d+ sleep 60/);
    const stat = (() => {
      try {
        return readFileSync(`/proc/${pid}/stat`, "utf8");
      } catch {
        return "";
      }
    })();
    assert.ok(stat === "" || /^\d+ \(.*\) Z/s.test(stat), `sleep ${pid} killed`);
  } finally {
    // only the fixture's own sleep, should the check have failed to kill it (never a reused pid)
    const environ = (() => {
      try {
        return readFileSync(`/proc/${pid}/environ`, "utf8");
      } catch {
        return "";
      }
    })();
    if (environ.includes(`TG_FIXTURE=${dir}\0`)) process.kill(pid, "SIGKILL");
  }
}

test(
  "pnpm test fails a file that forgets a child at once, instead of waiting for the child",
  { skip: process.platform !== "linux" },
  () => {
    failsLeaving(
      (_, pidFile) => `import { spawn } from "node:child_process";
import { writeFileSync } from "node:fs";
import { test } from "node:test";
test("forgets", () => {
  writeFileSync(${JSON.stringify(pidFile)}, String(spawn("sleep", ["60"], { stdio: "ignore" }).pid));
});
`,
    );
  },
);

test(
  "a child of a forked helper the test killed still counts, whatever the helper's cwd",
  { skip: process.platform !== "linux" },
  () => {
    failsLeaving((dir, pidFile) => {
      const helper = join(dir, "helper.mjs");
      writeFileSync(
        helper,
        `import { spawn } from "node:child_process";
import { writeFileSync } from "node:fs";
writeFileSync(${JSON.stringify(pidFile)}, String(spawn("sleep", ["60"], { stdio: "ignore" }).pid));
process.send("up");
`,
      );
      return `import { fork } from "node:child_process";
import { once } from "node:events";
import { test } from "node:test";
test("forks", async () => {
  const h = fork(${JSON.stringify(helper)}, { cwd: ${JSON.stringify(dir)}, stdio: ["ignore", "ignore", "inherit", "ipc"] });
  await once(h, "message");
  h.kill("SIGKILL");
  await once(h, "exit");
});
`;
    });
  },
);

test(
  "a worker thread sharing the environment leaves the file's marker alone",
  { skip: process.platform !== "linux" },
  () => {
    failsLeaving((dir, pidFile) => {
      const worker = join(dir, "worker.mjs");
      writeFileSync(worker, "");
      return `import { spawn } from "node:child_process";
import { once } from "node:events";
import { writeFileSync } from "node:fs";
import { test } from "node:test";
import { SHARE_ENV, Worker } from "node:worker_threads";
test("a worker, then a forgotten child", async () => {
  await once(new Worker(${JSON.stringify(worker)}, { env: SHARE_ENV }), "exit");
  writeFileSync(${JSON.stringify(pidFile)}, String(spawn("sleep", ["60"], { stdio: "ignore" }).pid));
});
`;
    });
  },
);
