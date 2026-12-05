import assert from "node:assert/strict";
import { test } from "node:test";
import { wifiChanges, wifiJson, wifiText } from "../src/castwifi.ts";
import { DEFAULTS } from "../../../mods/screencast/web/settings.ts";

const flags = (o: Record<string, string | true>) => new Map(Object.entries(o));

test("tg screencast wifi turns flags into checked settings", () => {
  assert.deepEqual(wifiChanges(flags({ mode: "join", ssid: "home net", psk: "", channel: "11", discovery: "off", json: true })),
    { net: "join", ssid: "home net", psk: "", channel: 11, discovery: false });
  assert.deepEqual(wifiChanges(flags({ port: "5000", "discovery-port": "5001" })), { port: 5000, discoveryPort: 5001 });
  assert.throws(() => wifiChanges(flags({ mode: "hotspot" })), /--mode must be off, ap or join/);
  assert.throws(() => wifiChanges(flags({ psk: "short" })), /--psk must be empty .* or 8 to 63/);
  assert.throws(() => wifiChanges(flags({ psk: true })), /--psk= for an open network/);
  assert.throws(() => wifiChanges(flags({ ssid: "a".repeat(33) })), /--ssid must be 1 to 32 bytes/);
  assert.throws(() => wifiChanges(flags({ channel: "14" })), /--channel must be 1 to 13/);
  assert.throws(() => wifiChanges(flags({ discovery: "yes" })), /--discovery must be on or off/);
  assert.throws(() => wifiChanges(flags({ password: "secret123" })), /unknown flag --password/);
});

test("the password is shown only when asked for", () => {
  const w = { ...DEFAULTS, net: "ap" as const, psk: "my secret pass" };
  assert.doesNotMatch(wifiText(w, false), /my secret pass/);
  assert.doesNotMatch(JSON.stringify(wifiJson(w, false)), /my secret pass/);
  assert.equal(wifiJson(w, false).pskState, "set");
  assert.match(wifiText(w, true), /my secret pass/);
  assert.equal(wifiJson(w, true).psk, "my secret pass");
  assert.match(wifiText({ ...w, psk: DEFAULTS.psk }, false), /public default: change it/);
  assert.match(wifiText(w, false), /tg screencast --host=192\.168\.4\.1 {3}or {3}tg screencast --discover/);
});
