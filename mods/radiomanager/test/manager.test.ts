import { execFileSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const dir = import.meta.dirname;
const root = tmpDir("tg-radio-manager-");
linuxC.after(() => rmSync(root, { recursive: true, force: true }));

linuxC.test("quiet waits for startup and init stop; guard or GPIO failure restores the remote agent", () => {
  const bin = join(root, "gfsk_test");
  execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-I", dir, "-I", join(dir, "../gen"),
    join(dir, "gfsk_test.c"), "-o", bin]);
  execFileSync(bin, [], { cwd: root, timeout: 5000, stdio: "pipe" });
});

linuxC.test("radio manager: guarded return across companion USB ports and passive new-boot reconciliation", () => {
  const bin = join(root, "manager_test");
  for (const path of ["sys", "dev", "data/tinkerglass/data/analog", "data/tinkerglass/data/foxhunt", "data/tinkerglass/run/analog"])
    mkdirSync(join(root, path), { recursive: true });
  execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-DTG_HOST", "-O1",
    "-I", dir, "-I", join(dir, "../gen"), "-I", join(dir, "../../../device/sdk"), "-include", join(dir, "fake.h"),
    join(dir, "manager_test.c"), ...["load", "gfsk", "generation"].map(name => join(dir, `../view/${name}.c`)),
    "-Wl,--wrap=radio_load", "-o", bin]);
  execFileSync(bin, [], { cwd: root, env: { TG_ROOT: root }, timeout: 15000, stdio: "pipe" });
});
