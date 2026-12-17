// The stack site's short presentation of a mod: one line and an icon per mod, the manifest's own text only on demand.
import type { Manifest } from "#core/mod/manifest.ts";
import type { IconName } from "#web/components/Icon.svelte";

// The stack site's flags live here, not in site.ts: site.ts stays as on main, so code and tests that only know main's
// site.ts never miss an export. The same rule as site.ts' SOURCE: a stack build is a preview build.
export const IS_STACK = import.meta.env?.VITE_TG_SOURCE === "preview" && import.meta.env?.VITE_TG_STACK === "1";
/** the `stack` commit this site was built from (the workflow's github.sha; the bundle version ends in its first 7 characters) */
export const STACK_SHA: string | undefined = /^[0-9a-f]{40}$/.test(import.meta.env?.VITE_TG_STACK_SHA ?? "") ? import.meta.env?.VITE_TG_STACK_SHA : undefined;

const TAGLINE: Record<string, string> = {
  aircraft_list: "Hide aircraft you don't fly",
  analog: "Analog FPV video on the goggles",
  background: "Home screen background",
  crashtest: "Crashes on purpose, for tests",
  foxhunt: "Find a transmitter on the ground",
  network: "Wi-Fi hotspot or client",
  osd_fonts: "OSD typefaces",
  pcdisplay: "Goggles as a PC monitor",
  radiomanager: "Required by Analog and Fox Hunt",
  screencast: "Watch the video on a PC",
  sounds: "Soft clicks and chimes",
  template: "Starter for new mods",
};
const ICON: Record<string, IconName> = {
  aircraft_list: "filter", analog: "antenna", background: "image", crashtest: "alert", foxhunt: "antenna", network: "wifi",
  osd_fonts: "log", pcdisplay: "monitor", radiomanager: "antenna", screencast: "cast", sounds: "bolt", template: "puzzle",
};

/** at most a few words: ours, else the manifest's summary up to its first colon or full stop */
export const tagline = (m: Pick<Manifest, "id" | "summary">): string => TAGLINE[m.id] ?? m.summary.split(/[:.]/)[0];
export const modIcon = (m: Pick<Manifest, "id">): IconName => ICON[m.id] ?? "puzzle";
/** manifest prose without arrow glyphs and em dashes */
export const plain = (s: string): string => s.replace(/\s*(→|->)\s*/g, " > ").replace(/\s*—\s*/g, ", ");
