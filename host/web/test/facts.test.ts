// facts.ts: where the site says a mod comes from.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { strToU8, zipSync } from "fflate";
import { tmpDir } from "../../leftovers.ts";
import { buildFacts } from "../facts.ts";

test("a pinned mod checked out from a local folder still names its repository", () => {
  const repo = tmpDir("facts-"), mod = join(repo, "mods-external/alpha");
  const git = (dir: string, ...args: string[]) => execFileSync("git", ["-C", dir, "-c", "user.name=t", "-c", "user.email=t@example.com", ...args], { encoding: "utf8" }).trim();
  const manifest = { schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "", platforms: {} };
  mkdirSync(mod, { recursive: true });
  writeFileSync(join(mod, "mod.json"), JSON.stringify(manifest));
  for (const dir of [repo, mod]) {
    git(dir, "init", "-q");
    git(dir, "commit", "-q", "--allow-empty", "-m", "one");
  }
  git(mod, "remote", "add", "origin", "/somewhere/alpha");
  const rev = git(mod, "rev-parse", "HEAD"), url = "https://github.com/me/alpha";
  const zip = join(repo, "bundle.zip");
  writeFileSync(zip, zipSync({ "bundle.json": strToU8(JSON.stringify({ version: "1", mods: [{ manifest, files: [] }] })) }));
  const source = (pin: object) => {
    writeFileSync(join(repo, "stack.json"), JSON.stringify({ mods: { alpha: pin } }));
    return buildFacts(repo, zip).mods[0].source;
  };
  assert.deepEqual(source({ url, ref: "best", rev }), { url, ref: "best", rev });
  assert.equal(source({ url, ref: "best", rev: "0".repeat(40) }), null, "another commit is not the pin's");
});
