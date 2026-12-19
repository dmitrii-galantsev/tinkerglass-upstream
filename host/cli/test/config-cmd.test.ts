import assert from "node:assert/strict";
import { test } from "node:test";
import { hiddenSettings } from "../../core/src/mod/manifest.ts";
import { parseSettingsSchema, removeKeys } from "../src/config-cmd.ts";

const settings = [
  "tinkerglass-settings\t1",
  "mod\tnetwork\tNetwork",
  "enum\tnetwork\tmode\thotspot\tMode\thotspot|join",
  "live\tnetwork\tmode",
  "string\tnetwork\tap_psk\t\tHotspot password",
  "secret\tnetwork\tap_psk",
  "pin\tnetwork\tcontrol_pin\t0000\tPIN",
  "bool\tother\tx\t1\tX",
].join("\n");

test("the installed settings file gives each key's type, live mark and secret mark; another mod's keys stay out", () => {
  const schema = parseSettingsSchema(settings, "network");
  assert.deepEqual(schema, {
    mode: { type: "enum", live: true, secret: false },
    ap_psk: { type: "string", live: false, secret: true },
    control_pin: { type: "pin", live: false, secret: false },
  });
  assert.deepEqual(hiddenSettings({ config: schema }, { mode: "join", ap_psk: "x", control_pin: "1", stray: "1" }), ["ap_psk", "control_pin", "stray"]);
});

test("removeKeys drops whole key lines only, and reports which keys it found", () => {
  const r = removeKeys("a=1\nab=2\nb=x=y\n", ["a", "b", "c"]);
  assert.equal(r.text, "ab=2\n");
  assert.deepEqual(r.removed, ["a", "b"]);
  assert.deepEqual(removeKeys("a=1\n", ["a"]), { text: "", removed: ["a"] });
});
