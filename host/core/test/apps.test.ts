import assert from "node:assert/strict";
import { test } from "node:test";
import { installedApp } from "../src/apps.ts";
import { moduleOf } from "../src/network-settings.ts";

const line = (id: string, run: string) => [id, "100", "Label", "", "", run, "", "", "app"].join("\t");
const MENU = [line("core.network.0", "core/bin/network"), line("core.network.1", "core/bin/network_mdns"), line("pcdisplay.0", "mods/pcdisplay/bin/pcdisplay"), line("themes.0", "")].join("\n") + "\n";

test("an app is launched by its entry or mod, and by the short name from before the mod became core.network", () => {
  for (const name of ["pcdisplay", "pcdisplay.0", "core.network", "core.network.1"]) assert.equal(installedApp(name, MENU), name);
  assert.equal(installedApp("network", MENU), "core.network");
  assert.equal(installedApp("network", line("network.0", "mods/network/bin/network")), "network", "a version that still has the mod");
  assert.deepEqual(["network", "core.network", "qol"].map(moduleOf), ["core.network", "core.network", "qol"]);
});

test("one the installed version does not have is an error, not a request that nothing answers", () => {
  for (const name of ["nope", "core", "pcdisplay.7", "themes"]) assert.throws(() => installedApp(name, MENU), new RegExp(`no app "${name}" in the installed`), name);
  assert.equal(installedApp("network", null), "core.network", "an unreadable menu refuses nothing");
});
