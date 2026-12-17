import { execFileSync } from "node:child_process";
import { chmodSync, copyFileSync, mkdirSync, mkdtempSync, realpathSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";

const sdk = join(import.meta.dirname, "../../../device/sdk");

test("radio manager client: pinned path, clean exec, lease FD 4 only, bounded and fail closed", (t) => {
  if (process.platform !== "linux") return t.skip("needs Linux /proc, flock and process groups");
  const dir = realpathSync(mkdtempSync(join(tmpdir(), "tg-radio-manager-")));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const exe = join(dir, "build");
  try {
    execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-DTG_HOST", "-I", sdk,
      join(import.meta.dirname, "radio-manager-client.c"), "-o", exe]);
  } catch (e) {
    if ((e as NodeJS.ErrnoException).code === "ENOENT") return t.skip("needs cc");
    throw e;
  }
  const root = join(dir, "root");
  mkdirSync(join(root, "data/tinkerglass/data"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/run"), { recursive: true });
  const mods = join(dir, "v1/mods");
  const place = (rel: string) => {
    const p = join(mods, rel);
    mkdirSync(join(p, ".."), { recursive: true });
    copyFileSync(exe, p);
    chmodSync(p, 0o755);
    return p;
  };
  const manager = place("radiomanager/bin/radiomanager");
  const client = place("analog/bin/analog_view");
  const env = { TG_ROOT: root, PATH: process.env.PATH, TG_TEST_RUN: process.env.TG_TEST_RUN ?? "" };
  const opts = { env, timeout: 30000, cwd: dir };
  execFileSync(exe, ["provision"], opts);
  execFileSync(client, ["client", manager], opts);

  const elsewhere = [join(dir, "x/bin/tool"), join(mods, "analog/tool"), join(mods, "analog/lib/tool"),
    join(dir, "v1/notmods/analog/bin/tool")];
  for (const p of elsewhere) {
    mkdirSync(join(p, ".."), { recursive: true });
    copyFileSync(exe, p);
    chmodSync(p, 0o755);
    execFileSync(p, ["unavailable", "-"], opts);
  }
});
