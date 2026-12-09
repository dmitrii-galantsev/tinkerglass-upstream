// Why the goggles are on USB but not usable: on Windows, libusb (the `usb`
// package, and Chrome's WebUSB) can only open an interface bound to WinUSB.
// DJI Assistant and similar tools bind the DUML interfaces to libusb-win32
// (libusb0) instead; node-usb's WebUSB layer then drops the device silently.
import { spawnSync } from "node:child_process";

export interface UsbInterfaceDriver {
  iface: number | null;
  service: string;
}

/** The driver Windows bound to each interface of the device (iface null = the device node). */
export function windowsDrivers(vid: number, pid: number): UsbInterfaceDriver[] {
  const id = `USB\\VID_${hex4(vid)}&PID_${hex4(pid)}*`;
  const ps = `@(Get-PnpDevice -PresentOnly | ? InstanceId -like '${id}' | % { [pscustomobject]@{ id = $_.InstanceId; service = $_.Service } }) | ConvertTo-Json -Compress`;
  const r = spawnSync("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", ps], {
    encoding: "utf8",
    timeout: 20_000,
  });
  if (r.status !== 0 || !r.stdout.trim()) return [];
  let rows: { id: string; service: string | null }[];
  try {
    rows = JSON.parse(r.stdout) as typeof rows;
  } catch {
    return [];
  }
  return rows
    .map((row) => {
      const mi = /&MI_([0-9A-F]{2})\\/i.exec(row.id);
      return { iface: mi ? parseInt(mi[1], 16) : null, service: row.service ?? "" };
    })
    .sort((a, b) => (a.iface ?? -1) - (b.iface ?? -1));
}

/**
 * Explain a device that is enumerated but cannot be opened. `iface` is the
 * interface the caller needs (DUML: 4).
 */
export function explainUnopenable(vid: number, pid: number, iface: number, openError: string): string {
  if (process.platform !== "win32")
    return `the goggles are on USB but cannot be opened (${openError}); on Linux check the udev rule in docs/dev.md`;
  const drivers = windowsDrivers(vid, pid);
  const mine = drivers.find((d) => d.iface === iface);
  const list = drivers
    .filter((d) => d.iface !== null)
    .map((d) => `${d.iface}=${d.service || "none"}`)
    .join(", ");
  const head = `the goggles are on USB but Windows does not let libusb open them (${openError})`;
  if (!mine)
    return `${head}. Interface ${iface} has no driver entry${list ? ` (interfaces: ${list})` : ""}; see docs/dev.md (Windows).`;
  if (/^winusb$/i.test(mine.service))
    return `${head}, although interface ${iface} uses WinUSB (interfaces: ${list}). Unplug and replug the goggles.`;
  const what = /^libusb0/i.test(mine.service)
    ? "libusb-win32 (libusb0, usually installed by DJI Assistant)"
    : mine.service || "no driver";
  return (
    `${head}: interface ${iface} (DUML) uses ${what}, but needs WinUSB. ` +
    `Zadig (https://zadig.akeo.ie): Options → List All Devices, pick "BULK Interface (Interface ${iface})", choose WinUSB, Replace Driver; then replug. ` +
    `See docs/dev.md (Windows). Interfaces: ${list}`
  );
}

function hex4(n: number): string {
  return n.toString(16).toUpperCase().padStart(4, "0");
}
