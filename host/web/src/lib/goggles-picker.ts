import { device } from "#core/contract.ts";

const store = "tg.goggles.usb";
type Pair = { product: string; name: string; version: string };

export function pairHistory(): Pair[] {
  try {
    const saved = JSON.parse(localStorage.getItem(store) ?? "[]");
    return saved.filter((p: Pair) => p && typeof p.product === "string" && typeof p.version === "string" &&
      typeof p.name === "string" && (!p.name || /^tinkerglass-[0-9a-f]{4}$/.test(p.name)));
  } catch { return []; }
}

export function rememberPair(usb: USBDevice, id: string, version: string) {
  const product = usb.productName;
  if (!product) return;
  const history = pairHistory();
  const name = /^[0-9a-f]{4}$/i.test(id) ? `tinkerglass-${id.toLowerCase()}` : history.find(p => p.product === product)?.name ?? "";
  try {
    localStorage.setItem(store, JSON.stringify([{ product, name, version }, ...history.filter(p => p.product !== product)]));
  } catch { return; }
}

export function usbChoices(devices: USBDevice[], history = pairHistory()) {
  const granted = devices.filter(d => d.vendorId === device.usb.vid);
  return granted.map((usb, index) => {
    const product = usb.productName;
    const unique = product && granted.filter(d => d.productName === product).length === 1;
    const saved = unique ? history.find(p => p.product === product) : undefined;
    return { usb, label: saved?.name || product || `USB device ${index + 1}`, version: saved?.version,
      last: !!saved && saved === history[0], ambiguous: !unique && granted.length > 1 };
  });
}
