// Checks shared by the PWA tests: what Chrome needs to install the app, and a PNG reader.
import assert from "node:assert/strict";
import { unzlibSync } from "fflate";
import { crc32 } from "../../core/src/png.ts";

export interface Png {
  w: number;
  h: number;
  rgba: Uint8Array;
}

/** Parse an 8-bit RGBA PNG as encodePng writes it (one IDAT, filter 0), checking every CRC. */
export function readPng(data: Uint8Array): Png {
  assert.deepEqual([...data.subarray(0, 8)], [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a], "PNG signature");
  const v = new DataView(data.buffer, data.byteOffset, data.byteLength);
  let at = 8,
    w = 0,
    h = 0;
  const idat: Uint8Array[] = [];
  while (at < data.length) {
    const len = v.getUint32(at);
    const type = String.fromCharCode(...data.subarray(at + 4, at + 8));
    const body = data.subarray(at + 8, at + 8 + len);
    assert.equal(v.getUint32(at + 8 + len), crc32(data.subarray(at + 4, at + 8 + len)), `CRC of ${type}`);
    if (type === "IHDR") {
      w = v.getUint32(at + 8);
      h = v.getUint32(at + 12);
      assert.deepEqual([body[8], body[9]], [8, 6], "8-bit RGBA");
    }
    if (type === "IDAT") idat.push(body);
    at += 12 + len;
  }
  const raw = unzlibSync(Buffer.concat(idat));
  assert.equal(raw.length, (w * 4 + 1) * h, "image data size");
  const rgba = new Uint8Array(w * h * 4);
  for (let y = 0; y < h; y++) {
    assert.equal(raw[y * (w * 4 + 1)], 0, "filter 0");
    rgba.set(raw.subarray(y * (w * 4 + 1) + 1, (y + 1) * (w * 4 + 1)), y * w * 4);
  }
  return { w, h, rgba };
}

export const pixel = (p: Png, x: number, y: number) => [...p.rgba.subarray((y * p.w + x) * 4, (y * p.w + x) * 4 + 4)];

/** The manifest fields Chrome's install check reads, with URLs resolved against the manifest's
 *  own URL; returns the icons' absolute URLs and sizes. */
export function checkManifest(m: Record<string, unknown>, manifestUrl: string) {
  for (const k of ["name", "short_name", "start_url", "scope", "display", "theme_color", "background_color"])
    assert.equal(typeof m[k], "string", `manifest.${k}`);
  assert.ok(["standalone", "fullscreen", "minimal-ui"].includes(m.display as string), "display");
  for (const k of ["theme_color", "background_color"]) assert.match(m[k] as string, /^#[0-9a-f]{6}$/, k);
  const start = new URL(m.start_url as string, manifestUrl),
    scope = new URL(m.scope as string, manifestUrl);
  assert.equal(start.origin, new URL(manifestUrl).origin, "start_url on the same origin");
  assert.ok(start.pathname.startsWith(scope.pathname), `start_url ${start.pathname} inside scope ${scope.pathname}`);
  const icons = (m.icons as { src: string; sizes: string; type: string; purpose?: string }[]).map((i) => ({
    ...i,
    url: new URL(i.src, manifestUrl),
    size: Number(i.sizes.split("x")[0]),
  }));
  for (const i of icons) assert.equal(i.type, "image/png", `${i.src} type`);
  const any = icons.filter((i) => (i.purpose ?? "any").split(" ").includes("any"));
  for (const size of [192, 512])
    assert.ok(
      any.some((i) => i.size === size),
      `a ${size}px icon with purpose "any"`,
    );
  assert.ok(
    icons.some((i) => i.purpose?.split(" ").includes("maskable")),
    "a maskable icon",
  );
  return { start, scope, icons };
}
