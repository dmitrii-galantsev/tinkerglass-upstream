// Shared clock math (mods/clock/web/clock.ts) and the manifest/contract the C program reads.
import assert from "node:assert/strict";
import { test } from "node:test";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import manifest from "../mod.json" with { type: "json" };
import contract from "../contract.json" with { type: "json" };
import {
  datePayloadHex, describeTime, formatLocal, formatOffset, formatOffsetLabel, formatUtc, NTP_SERVER_DEFAULT,
  PANEL_ENTRY, PANEL_WAIT_MS, ntpServerError, parseFields, parseLocal, parseNtpServer, parseOffset, parseUtc,
  partsOf, weekday
} from "../web/clock.ts";

test("the manifest and contract agree with the panel and the C program", () => {
  const validated = validateManifest(manifest, "mods/clock/mod.json");
  assert.equal(validated.id, "clock");
  assert.equal(validated.web?.panel, "web/Panel.svelte");
  assert.equal(manifest.menu[PANEL_ENTRY].kind, "hidden");
  assert.equal(manifest.menu[PANEL_ENTRY].run, contract.clock.bin);
  assert.equal(manifest.config.ntp_server.default, NTP_SERVER_DEFAULT);
  assert.equal(contract.ntp.server_default, NTP_SERVER_DEFAULT);
  assert.equal(contract.clock.id, manifest.id);
  assert.equal(manifest.home?.status, contract.clock.home_file);
  assert.deepEqual(manifest.config, { ntp_server: { type: "string", label: "NTP server", default: "pool.ntp.org", live: true, help: manifest.config.ntp_server.help } });
  assert.ok(PANEL_WAIT_MS > contract.duss.timeout_ms * 2 + contract.ntp.timeout_ms, "the panel waits past both DUSS timeouts and the NTP one");
});

test("the date payload is the 9-byte local time and signed UTC offset", () => {
  assert.equal(datePayloadHex(1797449919, -360), "ea070c100d262798fe");
  assert.equal(datePayloadHex(946684800, 0), "d00701010000000000");
  assert.equal(datePayloadHex(1797449919, 330), "ea070c110108274a01");
  assert.equal(formatLocal(1797449919, -360), "2026-12-16 13:38:39");
  assert.equal(formatUtc(1797449919), "2026-12-16 19:38:39");
  assert.equal(describeTime(1797449919, -360), "Wed 2026-12-16 13:38:39 GMT-6");
  assert.equal(weekday(1797449919, -360), "Wed");
  assert.deepEqual(partsOf(0, 0), { year: 1970, month: 1, day: 1, hour: 0, minute: 0, second: 0 });
  assert.throws(() => datePayloadHex(4102444800, 0), /year must be 1970 to 2099/);
  assert.throws(() => datePayloadHex(1797449919, 900), /offset/);
});

test("offsets and dates parse strictly", () => {
  for (const [text, want] of [["-06:00", -360], ["-0600", -360], ["GMT-6", -360], ["UTC+5:30", 330], ["Z", 0], ["GMT", 0], ["+14:00", 840]] as const)
    assert.equal(parseOffset(text), want, text);
  for (const bad of ["", "x", "-06:60", "+15:00", "+14:01", "UTC+24"])
    assert.equal(parseOffset(bad), null, bad);
  assert.equal(formatOffset(-360), "-06:00");
  assert.equal(formatOffset(330), "+05:30");
  assert.equal(formatOffsetLabel(-360), "GMT-6");
  assert.equal(formatOffsetLabel(330), "GMT+5:30");

  assert.equal(parseUtc("2026-12-16 19:38:39"), 1797449919);
  assert.equal(parseUtc("2026-12-16T13:38:39-06:00"), 1797449919);
  assert.equal(parseUtc("2026-12-16T19:38:39Z"), 1797449919);
  assert.equal(parseUtc("2026-02-29"), null);
  assert.equal(parseUtc("2024-02-29"), Date.UTC(2024, 1, 29) / 1000);
  assert.equal(parseUtc("2026-13-01"), null);
  assert.equal(parseUtc("not a date"), null);
  assert.equal(parseLocal("2026-12-16 13:38:39", -360), 1797449919);
  assert.equal(parseLocal("2026-12-16T13:38:39", -360), 1797449919);
  assert.equal(parseLocal("2026-12-16 13:38:39Z", -360), null);
  assert.equal(parseLocal("2026-02-30 00:00:00", 0), null);
});

test("key=value parsing and NTP server names", () => {
  assert.deepEqual(parseFields("a=1\r\nb=x=y\n\na=2\nnoequals\n"), { a: "1", b: "x=y" });
  assert.deepEqual(parseNtpServer("pool.ntp.org"), { host: "pool.ntp.org", port: 123 });
  assert.deepEqual(parseNtpServer("192.168.60.1:12345"), { host: "192.168.60.1", port: 12345 });
  assert.equal(parseNtpServer("a b"), null);
  assert.equal(parseNtpServer("host:0"), null);
  assert.equal(parseNtpServer("host:70000"), null);
  assert.equal(parseNtpServer("2001:db8::1"), null);
  assert.equal(ntpServerError(""), "the NTP server is empty");
  assert.match(ntpServerError("a b")!, /HOST or HOST:PORT/);
  assert.equal(ntpServerError("192.168.1.1"), null);
});
