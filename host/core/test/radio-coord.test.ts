import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";

test("radio coordination: foreground handoff, worker lifetime, recovery and drain", (t) => {
  if (process.platform !== "linux") return t.skip("needs Linux flock and CLOCK_BOOTTIME");
  const dir = mkdtempSync(join(tmpdir(), "tg-radio-coord-"));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const exe = join(dir, "test");
  try {
    execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-I",
      join(import.meta.dirname, "../../../device/sdk"), join(import.meta.dirname, "radio-coord.c"), "-o", exe]);
  } catch (e) {
    if ((e as NodeJS.ErrnoException).code === "ENOENT") return t.skip("needs cc");
    throw e;
  }
  execFileSync(exe, [], { cwd: dir, timeout: 10000 });
});
