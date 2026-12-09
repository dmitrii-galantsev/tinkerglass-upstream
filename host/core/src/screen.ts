// Screenshots of the goggles' UI (the GUI plane that dji_glasses draws, not the
// video plane), through core.display: write the scale into run/display/
// screencap.req, the module answers with run/display/screencap.bgra
// (BGRA, 1920x1080 divided by the scale). Needs a running session.
import { device, devPath } from "./contract.ts";
import { shq, sleep, type Device } from "./device.ts";

export interface Shot {
  w: number;
  h: number;
  /** RGBA, row-major */
  rgba: Uint8Array;
  scale: number;
}

export const SCALES = device.limits.screencap_scales;

/** Take one screenshot. `opaque` (default) sets alpha to 255: the UI is
 *  composited over the video, and transparent parts are dark in practice. */
export async function screenshot(
  dev: Device,
  opts: { scale?: number; opaque?: boolean; timeoutMs?: number } = {},
): Promise<Shot> {
  const want = SCALES.includes(opts.scale ?? 1) ? (opts.scale ?? 1) : 1;
  const req = devPath("run", device.files.screencap_req),
    cap = devPath("run", device.files.screencap);
  const err = `${cap}.err`;
  await dev.sh(`rm -f ${shq(cap)} ${shq(err)}; echo ${want} > ${shq(req)}`);
  const end = Date.now() + (opts.timeoutMs ?? 5000);
  let ready = false;
  while (!ready && Date.now() < end) {
    await sleep(120);
    // core.display answers with the picture, or with why there is none (an older one: nothing)
    const r = await dev.sh(`if [ -f ${shq(cap)} ]; then echo ok; elif [ -f ${shq(err)} ]; then cat ${shq(err)}; fi`);
    if (r.out.trim() === "ok") ready = true;
    else if (r.out.trim()) throw new Error(`no screenshot: ${r.out.trim()}`);
  }
  if (!ready) throw new Error("no screenshot: is a session running with core.display? (status, logs)");
  const bgra = await dev.pull(cap);
  // an older core.display ignores the scale: accept any of the known sizes
  const { w: W, h: H } = device.screen;
  const scale = SCALES.find((s) => bgra.length === (W / s) * (H / s) * 4);
  if (!scale) throw new Error(`screenshot has an unexpected size (${bgra.length} bytes)`);
  const rgba = bgra;
  for (let i = 0; i < rgba.length; i += 4) {
    const b = rgba[i];
    rgba[i] = rgba[i + 2];
    rgba[i + 2] = b;
    if (opts.opaque !== false) rgba[i + 3] = 255;
  }
  return { w: W / scale, h: H / scale, rgba, scale };
}
