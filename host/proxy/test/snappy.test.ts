import assert from "node:assert/strict";
import { test } from "node:test";
import { decodeSnappyBlock } from "../src/snappy.ts";

function literalBlock(input: Uint8Array): Uint8Array {
  const header: number[] = [];
  let length = input.length;
  while (length >= 128) { header.push((length & 0x7f) | 0x80); length >>>= 7; }
  header.push(length);
  if (input.length <= 60) header.push((input.length - 1) << 2);
  else { header.push(60 << 2, input.length - 1); }
  return Uint8Array.from([...header, ...input]);
}

test("Snappy raw blocks decode literals and overlapping copies within the output limit", () => {
  assert.deepEqual(decodeSnappyBlock(literalBlock(new TextEncoder().encode("bundle payload")), 100),
    new TextEncoder().encode("bundle payload"));
  assert.deepEqual(decodeSnappyBlock(Uint8Array.from([5, 0, 97, 1, 1]), 5),
    new TextEncoder().encode("aaaaa"));
  assert.throws(() => decodeSnappyBlock(literalBlock(new Uint8Array(65)), 64), /size limit/);
  assert.throws(() => decodeSnappyBlock(Uint8Array.from([0x81, 0x80, 0x40]), 128), /size limit/);
});

test("Snappy rejects truncated, overlong, and malformed copy blocks", () => {
  for (const block of [
    new Uint8Array(),
    Uint8Array.from([0x80]),
    Uint8Array.from([0x80, 0x80, 0x80, 0x80, 0x10]),
    Uint8Array.from([4, 0]),
    Uint8Array.from([1, 1, 0]),
    Uint8Array.from([1, 0, 97, 0]),
  ]) assert.throws(() => decodeSnappyBlock(block, 128));
});
