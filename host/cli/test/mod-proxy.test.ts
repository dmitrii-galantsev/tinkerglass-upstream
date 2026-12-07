import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { test } from "node:test";

const cli = fileURLToPath(new URL("../src/main.ts", import.meta.url));

test("tg mod proxy is registered and validates its options", () => {
  const help = spawnSync(process.execPath, [cli, "help"], { encoding: "utf8" });
  assert.equal(help.status, 0, help.stderr);
  assert.match(help.stdout, /tg mod proxy/);
  assert.match(help.stdout, /\$XDG_CACHE_HOME\/tinkerglass\/mods if absolute, otherwise ~\/\.cache\/tinkerglass\/mods/);
  const invalid = spawnSync(process.execPath, [cli, "mod", "proxy", "--unexpected", "--json"], { encoding: "utf8" });
  assert.equal(invalid.status, 1, invalid.stderr);
  assert.match(JSON.parse(invalid.stdout).error, /unknown mod proxy option --unexpected/);
});
