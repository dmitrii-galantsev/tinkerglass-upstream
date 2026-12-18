// The /screen page's own PanelClient for Screen Cast over USB: the same device operations the
// sandboxed Screen Cast panel receives from panel-host.ts, without an iframe.
import type { PanelClient, PanelStatus } from "#tg/panel";
import { device, devPath } from "#core/contract.ts";
import { Code, connectControl, openInterface, Role, USB_PROTOCOL, type UsbInterface } from "#core/link.ts";
import { PanelPreferences } from "#web/panel-host.ts";
import { app } from "#web/app.svelte.ts";

const MOD = "screencast";

export function screencastClient(version: string): PanelClient {
  const preferences = () => new PanelPreferences(window.localStorage, MOD);
  let video: UsbInterface | null = null;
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
      return app.g!.readFile(devPath("data", `${MOD}/${path}`), device.limits.ram_bytes);
    },
    writeData: async () => { throw new Error("Screen Cast has no data files"); },
    removeData: async () => { throw new Error("Screen Cast has no data files"); },
    readFile: async (path) => {
      const goggles = app.g;
      if (!goggles) throw new Error("goggles disconnected");
      let bytes: Uint8Array | null;
      if (goggles.via === "link") {
        if (!app.link) throw new Error("control link disconnected");
        bytes = await app.link.readWhole(path, device.limits.ram_bytes + 1);
      } else {
        if (!app.dev) throw new Error("ADB disconnected");
        bytes = await app.dev.pull(path, device.limits.ram_bytes + 1);
      }
      if (!bytes) throw new Error("file not found");
      if (bytes.length > device.limits.ram_bytes) throw new Error("file exceeds size limit");
      return bytes;
    },
    writeRunFile: async (name, bytes) => {
      idle();
      const goggles = app.g;
      if (!goggles) throw new Error("goggles disconnected");
      await goggles.writeFile(devPath("run", `${MOD}/${name}`), bytes);
    },
    getPreference: async (key) => preferences().get(key),
    setPreference: async (key, value) => { preferences().set(key, value); },
    restart: async () => { idle(); await app.restart(); },
    requestRestart: async () => true,
    launch: async (index, args = [], options = {}) => {
      idle();
      const usb = app.usb ?? app.dev?.usb;
      if (!usb) throw new Error("goggles disconnected");
      const existing = app.link;
      const control = existing ?? await connectControl(usb, 0, Role.WEB_APP, "tinkerglass screen");
      try {
        const r = await control.launch({
          entry: `${MOD}.${index}`, args, replace: options.replace ?? true,
          readyTimeoutMs: device.limits.link_ready_max_ms,
        });
        return { alreadyRunning: r.code === Code.ALREADY_RUNNING };
      } finally {
        if (!existing) await control.close();
      }
    },
    switchUsb: async () => { idle(); await app.switchUsb(); },
    video: {
      open: async () => {
        idle();
        const usb = app.usb ?? app.dev?.usb;
        if (!usb) throw new Error("goggles disconnected");
        if (video) throw new Error("the video interface is already open");
        video = await openInterface(usb, USB_PROTOCOL.video, "video interface");
      },
      send: async (bytes) => {
        if (!video) throw new Error("video interface is not open");
        await video.send(bytes);
      },
      recv: async () => {
        if (!video) throw new Error("video interface is not open");
        return video.recv();
      },
      close: async () => {
        const open = video;
        video = null;
        if (open) await open.close();
      },
    },
    close: () => { void client.video.close(); },
  };
  return client;
}
