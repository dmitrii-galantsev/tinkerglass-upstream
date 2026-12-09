// The stack site's short presentation of a mod: one line and an icon per mod, the manifest's own text only on demand.
import type { Manifest } from "#core/mod/manifest.ts";
import type { IconName } from "#web/components/Icon.svelte";

const TAGLINE: Record<string, string> = {
  analog: "Analog FPV video on the goggles",
  background: "Home screen background",
  crashtest: "Crashes on purpose, for tests",
  network: "Wi-Fi hotspot or client",
  osd_fonts: "OSD typefaces",
  pcdisplay: "Goggles as a PC monitor",
  screencast: "Watch the video on a PC",
  sounds: "Soft clicks and chimes",
  template: "Starter for new mods",
};
const ICON: Record<string, IconName> = {
  analog: "antenna", background: "image", crashtest: "alert", network: "wifi", osd_fonts: "log",
  pcdisplay: "monitor", screencast: "cast", sounds: "bolt", template: "puzzle",
};

/** at most a few words: ours, else the manifest's summary up to its first colon or full stop */
export const tagline = (m: Pick<Manifest, "id" | "summary">): string => TAGLINE[m.id] ?? m.summary.split(/[:.]/)[0];
export const modIcon = (m: Pick<Manifest, "id">): IconName => ICON[m.id] ?? "puzzle";
/** manifest prose without arrow glyphs and em dashes */
export const plain = (s: string): string => s.replace(/\s*(→|->)\s*/g, " > ").replace(/\s*—\s*/g, ", ");
