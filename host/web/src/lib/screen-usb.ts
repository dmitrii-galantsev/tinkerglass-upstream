// The /screen page's own PanelClient for Screen Cast over USB: the same device operations the
// sandboxed Screen Cast panel receives from panel-host.ts, without an iframe.
import type { PanelClient, PanelStatus } from "#tg/panel";
import { device, devPath } from "#core/contract.ts";
import { Code, type Pipe } from "#core/link.ts";
import { PanelPreferences } from "#web/panel-host.ts";
import { app } from "#web/app.svelte.ts";

const MOD = "screencast";

export function screencastClient(version: string): PanelClient {
  const preferences = () => new PanelPreferences(window.localStorage, MOD);
  let stream: Pipe | null = null;
  const idle = () => { if (app.busy) throw new Error(`app busy: ${app.busy}`); };

  const client: PanelClient = {
    manifest: { id: MOD, name: "Screen Cast", version },
    asset: async () => { throw new Error("panel asset not available"); },
    status: async (): Promise<PanelStatus> => {
      const status = await app.g!.status();
      const installed = status?.mods?.find((item) => item.id === MOD);
      return {
        installed: !!installed,
        version: installed?.version ?? version,
        running: !!status?.session.running,
        usb: status?.usb ? { enabled: status.usb.enabled, active: status.usb.active } : null,
      };
    },
    getConfig: async () => app.g!.getConfig(MOD),
    setConfig: async (values) => {
      idle();
      await app.g!.setConfig(MOD, values);
    },
    readData: async (slot) => {
      const path = app.bundle?.meta.mods.find((m) => m.manifest.id === MOD)?.manifest.data?.[slot]?.file;
      if (!path) throw new Error("unknown data slot");
      return app.g!.readFile(devPath("data", `${MOD}/${path}`), device.limits.archive_bytes);
    },
    writeData: async () => { throw new Error("Screen Cast has no data files"); },
    removeData: async () => { throw new Error("Screen Cast has no data files"); },
    readFile: async (path) => {
      const goggles = app.g;
      if (!goggles) throw new Error("goggles disconnected");
      const bytes = await goggles.link.readWhole(path, device.limits.archive_bytes + 1);
      if (!bytes) throw new Error("file not found");
      if (bytes.length > device.limits.archive_bytes) throw new Error("file exceeds size limit");
      return bytes;
    },
    writeRunFile: async (name, bytes) => {
      idle();
      const goggles = app.g;
      if (!goggles) throw new Error("goggles disconnected");
      await goggles.writeFile(devPath("run", `${MOD}/${name}`), bytes);
    },
    // the page watches the goggles; sharing this computer's screen is a panel's (panel-host.ts)
    capture: { start: async () => { throw new Error("screen capture is not available on this page"); } },
    getPreference: async (key) => preferences().get(key),
    setPreference: async (key, value) => { preferences().set(key, value); },
    restart: async () => { idle(); await app.restart(); },
    requestRestart: async () => true,
    launch: async (index, args = [], options = {}) => {
      idle();
      const goggles = app.g;
      if (!goggles) throw new Error("goggles disconnected");
      const r = await goggles.link.launch({
        entry: `${MOD}.${index}`, args, replace: options.replace ?? true,
        readyTimeoutMs: device.limits.link_ready_max_ms,
      });
      return { pid: r.pid, alreadyRunning: r.code === Code.ALREADY_RUNNING };
    },
    switchUsb: async () => { idle(); await app.switchUsb(); },
    stream: {
      open: async (opts = {}) => {
        idle();
        const goggles = app.g;
        if (!goggles) throw new Error("goggles disconnected");
        if (stream) throw new Error("the stream is already open");
        stream = await goggles.link.openStream(MOD, opts.pid ?? 0);
      },
      send: async (bytes: Uint8Array) => {
        if (!stream) throw new Error("the stream is not open");
        await stream.send(bytes);
      },
      recv: async () => {
        if (!stream) throw new Error("the stream is not open");
        return stream.recv();
      },
      close: async () => {
        const open = stream;
        stream = null;
        if (open) await open.close();
      },
    },
    close: () => { void client.stream.close(); },
  };
  return client;
}
