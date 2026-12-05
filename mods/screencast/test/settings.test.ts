// The Wi-Fi settings check shared by the panel and `tg screencast wifi`: it must refuse what the
// bridge refuses (bridge/wifi.c check_cfg) and nothing it takes.
import assert from "node:assert/strict";
import { test } from "node:test";
import { DEFAULTS, fromConfig, invalid, problems, pskState, reach, toConfig } from "../web/settings.ts";

test("the name is 1 to 32 bytes of UTF-8, not characters", () => {
  assert.equal(invalid("ssid", "a".repeat(32)), null);
  assert.match(invalid("ssid", "a".repeat(33))!, /1 to 32 bytes \(this is 33\)/);
  assert.equal(invalid("ssid", "é".repeat(16)), null);                // 32 bytes
  assert.match(invalid("ssid", `${"é".repeat(16)}a`)!, /this is 33/);  // 17 characters, 33 bytes
  assert.match(invalid("ssid", "日本語".repeat(4))!, /this is 36/);
  assert.match(invalid("ssid", "")!, /1 to 32 bytes/);
  assert.equal(invalid("ssid", "my net 5G"), null);
});

test("names and passwords with quotes, backslashes or control characters are refused", () => {
  for (const bad of ['a"b', "a\\b", "a\nb", "a\tb", "a\x7fb", "a\x00b"]) {
    assert.match(invalid("ssid", bad)!, /quotes, backslashes or control/, JSON.stringify(bad));
    assert.match(invalid("psk", `${bad}cdefgh`)!, /quotes, backslashes, control/, JSON.stringify(bad));
  }
  assert.equal(invalid("ssid", "it's"), null);
  assert.equal(invalid("psk", "it's fine!"), null);
});

test("a password is empty (open) or 8 to 63 printable ASCII characters", () => {
  assert.equal(invalid("psk", ""), null);
  assert.match(invalid("psk", "a".repeat(7))!, /8 to 63 characters \(this is 7\)/);
  assert.equal(invalid("psk", "a".repeat(8)), null);
  assert.equal(invalid("psk", "a".repeat(63)), null);
  assert.match(invalid("psk", "a".repeat(64))!, /this is 64/);
  assert.match(invalid("psk", "pässwört")!, /non-ASCII/);
});

test("the hotspot channel is 1 to 13, ports 1 to 65535", () => {
  assert.match(invalid("channel", "0")!, /1 to 13/);
  assert.equal(invalid("channel", "1"), null);
  assert.equal(invalid("channel", "13"), null);
  assert.match(invalid("channel", "14")!, /1 to 13/);
  assert.match(invalid("channel", "6.5")!, /1 to 13/);
  assert.match(invalid("channel", "")!, /1 to 13/);
  assert.equal(invalid("port", "47800"), null);
  for (const bad of ["0", "65536", "-1", "80a", ""]) assert.match(invalid("port", bad)!, /1 to 65535/, bad);
  assert.match(invalid("net", "hotspot")!, /must be off, ap or join/);
});

test("stored values read as the bridge reads them", () => {
  assert.deepEqual(fromConfig({}), DEFAULTS);
  const w = fromConfig({ net: "join", wifi_ssid: "home", wifi_psk: "", wifi_channel: "20", wifi_port: "x", wifi_discovery: "0", wifi_discovery_port: "5000" });
  assert.deepEqual(w, { ...DEFAULTS, net: "join", ssid: "home", psk: "", channel: 13, discovery: false, discoveryPort: 5000 });
  assert.equal(fromConfig({ net: "mesh" }).net, "off");
  assert.deepEqual(toConfig({ net: "ap", channel: 11, discovery: false }), { net: "ap", wifi_channel: "11", wifi_discovery: "0" });
  assert.deepEqual(problems({ ...DEFAULTS, psk: "short", channel: 14 }), { psk: invalid("psk", "short"), channel: invalid("channel", "14") });
});

test("the password state and how a PC connects", () => {
  assert.equal(pskState(DEFAULTS.psk), "default");
  assert.equal(pskState(""), "open");
  assert.equal(pskState("correct horse"), "set");
  assert.deepEqual(reach(DEFAULTS), { address: null, commands: ["tg screencast"] });
  assert.deepEqual(reach({ ...DEFAULTS, net: "ap" }), { address: "192.168.4.1", commands: ["tg screencast --host=192.168.4.1", "tg screencast --discover"] });
  assert.deepEqual(reach({ ...DEFAULTS, net: "ap", port: 5000, discovery: false }).commands, ["tg screencast --host=192.168.4.1:5000"]);
  assert.deepEqual(reach({ ...DEFAULTS, net: "join" }), { address: null, commands: ["tg screencast --discover"] });
  assert.deepEqual(reach({ ...DEFAULTS, net: "join", discoveryPort: 5001 }).commands, ["tg screencast --host=ADDRESS"]);
});
