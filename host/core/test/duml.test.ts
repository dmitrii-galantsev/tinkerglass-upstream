import assert from "node:assert/strict";
import { test } from "node:test";
import { crc16, crc8, enablePlan, makePkt, parseHandshake, reassemble, frame } from "../src/duml.ts";

const hex = (b: Uint8Array) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("");

test("ADB-enable packet matches the vector verified on fw 01.00.1600", () => {
  assert.equal(hex(makePkt(0x1b, 0x07, 0x64, [0x01], 0x40, 0x2711)), "550e04662a1b112740076401349d");
});

test("CRC tables match the original toolya tables", () => {
  // first entries of toolya core T8/T16
  assert.equal(crc8(new Uint8Array([])), 0x77);
  const t8 = [0x00, 0x5e, 0xbc, 0xe2, 0x61, 0x3f, 0xdd, 0x83];
  for (let i = 0; i < t8.length; i++) {
    // crc8 with seed s over [b] = T8[s ^ b]; choose b so that s ^ b = i
    assert.equal(crc8(new Uint8Array([0x77 ^ i])), t8[i]);
  }
  assert.equal(crc16(new Uint8Array([0x92 ^ 1])) ^ (0x3692 >> 8), 0x1189);
});

test("enable plan: handshake of 28 frames, known cmd_id first, no candidates unless scanning", () => {
  const p = enablePlan(100, []);
  assert.equal(p.handshake.length, 28);
  assert.equal(p.enable[10], 100);
  assert.equal(p.candidates.length, 0);
  const s = enablePlan(100, [100, 101, 102]);
  assert.deepEqual(
    s.candidates.map((c) => c[10]),
    [101, 102],
  );
});

test("parses the firmware version from a fragmented handshake answer", () => {
  const xml = '<dji><device id="wm170" formal="01.00.1600"/></dji>';
  const bytes = new TextEncoder().encode(xml);
  const hdr = [0x1b, 0x2a, 0x10, 0x27, 0x80, 0x00, 0x01]; // routing bytes of a reply
  const a = frame([...hdr, ...bytes.subarray(0, 20)]);
  const b = frame([...hdr, ...bytes.subarray(20)]);
  const blob = new Uint8Array([...a, ...b]);
  assert.match(reassemble(blob), /formal="01\.00\.1600"/);
  const r = parseHandshake(blob);
  assert.equal(r.firmware, "01.00.1600");
  assert.equal(r.device, "wm170");
});
