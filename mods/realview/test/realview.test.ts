import { execFileSync } from "node:child_process";
import { rmSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

linuxC.test("Real View: only a live hunt, reversible experiments and no takeover", () => {
  const dir = tmpDir("tg-realview-");
  try {
    const exe = join(dir, "test");
    execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2",
      "-I", join(import.meta.dirname, "../../../device/sdk"), "-I", join(import.meta.dirname, "../gen"),
      "-Wl,--export-dynamic", join(import.meta.dirname, "test.c"), "-pthread", "-ldl", "-o", exe]);
    execFileSync(exe, [], { cwd: dir });
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
