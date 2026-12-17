import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, rmSync } from "node:fs";
import { join, resolve } from "node:path";
import { linuxC } from "../../testing.ts";
import { tmpDir } from "../../leftovers.ts";

const root = resolve(import.meta.dirname, "../../..");
const analog = join(root, "mods/analog");
const fox = join(root, "mods/foxhunt");

linuxC.test("Analog and Fox Hunt: two-way handoff, recording refusal and unconfirmed return", (t) => {
  if (!existsSync(analog) || !existsSync(fox)) return t.skip("needs both local mods");
  const cwd = tmpDir("handoff-");
  t.after(() => rmSync(cwd, { recursive: true, force: true }));
  const build = (name: string, sources: string[]) => execFileSync("cc", [
    "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-format-truncation",
    "-D_GNU_SOURCE", "-DTG_HOST", "-DFH_REAL_SESSION", '-DSERVICE_SETTINGS="settings.conf"', "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
    "-Idevice/sdk", "-Idevice/runtime/common", "-Imods/analog/gen", "-Imods/foxhunt/gen", "-Imods/foxhunt/receiver/view",
    ...sources, "-pthread", "-lm", "-ldl", "-o", join(cwd, name),
  ], { cwd: root });
  build("fox", ["mods/foxhunt/test/fh_radio_stub.c", "mods/foxhunt/phaselog/cov4.c"]);
  build("handoff", ["host/core/test/radio-handoff/authority.c", "host/core/test/radio-handoff/fox.c",
    "host/core/test/radio-handoff/run.c", "device/runtime/common/tgc.c", "mods/analog/view/service.c", "mods/analog/view/settings.c"]);
  for (const unverified of ["analog", "foxhunt"]) {
    const dir = join(cwd, unverified);
    mkdirSync(dir);
    const env = { TG_ROOT: dir, TG_TEST_RUN: process.env.TG_TEST_RUN, TG_TEST_RADIO_DRAIN_MS: "100",
      FH_STUB_EXE: join(cwd, "fox"), STUB_UNVERIFIED: unverified === "foxhunt" ? "1" : undefined };
    execFileSync(join(cwd, "handoff"), [], { cwd: dir, env, timeout: 15000, stdio: "pipe" });
  }
});
