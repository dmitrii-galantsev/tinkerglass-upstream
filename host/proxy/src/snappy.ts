/** Decode one raw Snappy block, refusing oversized output before allocation. */
export function decodeSnappyBlock(input: Uint8Array, maxOutput: number): Uint8Array {
  let at = 0, expected = 0, shift = 0;
  for (;;) {
    if (at >= input.length || shift > 28) throw new Error("invalid Snappy length");
    const byte = input[at++];
    const part = byte & 0x7f;
    if (shift === 28 && part > 0x0f) throw new Error("invalid Snappy length");
    expected += part * 2 ** shift;
    if (!(byte & 0x80)) break;
    shift += 7;
  }
  if (expected > maxOutput) throw new SnappySizeError();
  const output = new Uint8Array(expected);
  let written = 0;
  while (at < input.length) {
    const tag = input[at++];
    const type = tag & 3;
    let length: number, offset: number;
    if (type === 0) {
      const code = tag >>> 2;
      if (code < 60) length = code + 1;
      else {
        const bytes = code - 59;
        if (bytes > 4 || at + bytes > input.length) throw new Error("invalid Snappy literal length");
        length = 0;
        for (let i = 0; i < bytes; i++) length += input[at++] * 2 ** (8 * i);
        length++;
      }

      if (length > expected - written || length > input.length - at)
        throw new Error("invalid Snappy literal");
      output.set(input.subarray(at, at + length), written);
      at += length;
    } else {
      if (type === 1) {
        if (at >= input.length) throw new Error("invalid Snappy copy");
        length = 4 + ((tag >>> 2) & 7);
        offset = ((tag & 0xe0) << 3) | input[at++];
      } else if (type === 2) {
        if (at + 2 > input.length) throw new Error("invalid Snappy copy");
        length = 1 + (tag >>> 2);
        offset = input[at] | (input[at + 1] << 8);
        at += 2;
      } else {
        if (at + 4 > input.length) throw new Error("invalid Snappy copy");
        length = 1 + (tag >>> 2);
        offset = (input[at] | (input[at + 1] << 8) | (input[at + 2] << 16) | (input[at + 3] << 24)) >>> 0;
        at += 4;
      }
      if (!offset || offset > written || length > expected - written)
        throw new Error("invalid Snappy copy");
      for (let i = 0; i < length; i++) output[written + i] = output[written + i - offset];
    }
    written += length;
  }
  if (written !== expected) throw new Error("invalid Snappy output length");
  return output;
}

export class SnappySizeError extends Error {
  constructor() { super("decompressed attestation exceeds size limit"); }
}
