// `tg screencast --serve` and `--stop`: the bridge's launch requests that a tap in the console
// cannot be told apart from by name. A plain launch request is USB (mods/screencast/README.md).
import { device, devPath } from "../../core/src/contract.ts";
import { launchApp } from "../../core/src/apps.ts";
import { shq, sleep, type Device } from "../../core/src/device.ts";

const RUN = "screencast";
const LOG = devPath("run", `${RUN}/${device.files.bridge_log}`);
const STATUS = devPath("run", `${RUN}/${device.home.status}`);
const POLL_MS = 250;
/** The network link may still be starting (device.limits.link_ready_max_ms) before the bridge answers. */
const SERVE_MS = device.limits.link_ready_max_ms + 10000;
const STOP_MS = 10000;

/** The log's inode and text: every bridge opens a log of its own. */
async function readLog(dev: Device): Promise<{ id: string; text: string }> {
  const r = await dev.sh(`set -- $(ls -i ${shq(LOG)} 2>/dev/null); echo "$1"; cat ${shq(LOG)} 2>/dev/null`);
  const nl = r.out.indexOf("\n");
  return { id: r.out.slice(0, nl < 0 ? 0 : nl).trim(), text: nl < 0 ? "" : r.out.slice(nl + 1) };
}

/** Start the bridge serving the network link (no USB fallback), replacing a running one. Resolves with the
 *  line that says where it listens; throws with the bridge's reason when it does not. */
export async function serveNetwork(dev: Device, log: (s: string) => void, timeoutMs = SERVE_MS): Promise<string> {
  const before = await readLog(dev);
  await launchApp(dev, "screencast", ["--network"]);
  log("asked the goggles to serve the network");
  const end = Date.now() + timeoutMs;
  let now = before;
  while (Date.now() < end) {
    await sleep(POLL_MS);
    now = await readLog(dev);
    if (now.id === before.id && now.id) continue;
    const bad = /\bnot serving: (.*)$/m.exec(now.text);
    if (bad) throw new Error(bad[1]);
    const up = /\blistening on (\S+) TCP (\d+)$/m.exec(now.text);
    if (up) return `serving the network on ${up[1]}:${up[2]} (tg screencast --discover, or --host=${up[1]})`;
    if (/\bmode usb\b/.test(now.text)) throw new Error("the bridge chose USB: this build's bridge does not know --network (push the screencast mod)");
  }
  const tail = now.text.trim().split("\n").slice(-3).join(" | ");
  throw new Error(`the bridge did not start listening within ${Math.round(timeoutMs / 1000)} s${tail ? `: ${tail}` : " (no log; tg logs --mod=screencast)"}`);
}

/** Stop a running bridge (a watching PC gets DONE). Resolves false when none was running. */
export async function stopServing(dev: Device, timeoutMs = STOP_MS): Promise<boolean> {
  const running = (await dev.sh(`[ -e ${shq(STATUS)} ]`)).code === 0;
  await launchApp(dev, "screencast", ["--stop"]);
  const end = Date.now() + timeoutMs;
  while (running && Date.now() < end) {
    await sleep(POLL_MS);
    if ((await dev.sh(`[ -e ${shq(STATUS)} ]`)).code !== 0) return true;
  }
  if (running) throw new Error("the bridge did not stop within " + Math.round(timeoutMs / 1000) + " s (tg logs --mod=screencast)");
  return false;
}
