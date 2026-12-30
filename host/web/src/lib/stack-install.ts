import type { Bundle } from "#core/bundle.ts";
import type { InstalledMod } from "#core/mod/installed.ts";
import { isCore, requiredIds, type Manifest } from "#core/mod/manifest.ts";

export function stackMod(id: string) {
  return !isCore(id) && id !== "crashtest" && id !== "template";
}

export function stackChoices(bundle: Bundle) {
  return bundle.meta.mods.filter(({ manifest }) => manifest.schema === 3 && stackMod(manifest.id));
}

/** The stack bundle's mods in the catalog's Local shape: selected and previewed like From this site. */
export function stackLocalMods(bundle: Bundle | null): { id: string; directory: string; manifest: Manifest }[] {
  if (!bundle) return [];
  return stackChoices(bundle).map(({ manifest }) => ({ id: manifest.id, directory: "", manifest }));
}

export function toggleBundle(id: string, selected: string[], removed: string[]) {
  return { selected: selected.includes(id) ? selected.filter((item) => item !== id) : [...selected, id],
    removed: removed.filter((item) => item !== id) };
}

export function withBundleDependencies(choices: ReturnType<typeof stackChoices>, selected: string[], reserved: string[]) {
  const available = new Map(choices.map(({ manifest }) => [manifest.id, manifest]));
  const ids = new Set(selected);
  for (const id of ids) {
    const mod = available.get(id);
    if (!mod) continue;
    for (const dep of requiredIds(mod)) {
      if (available.has(dep) && !reserved.includes(dep)) ids.add(dep);
    }
  }
  return [...ids];
}

/** A link to one setup, /app/?preset=<id>: installs these mods alone, then saves these settings. */
export interface Preset { id: string; name: string; mods: string[]; config: Record<string, Record<string, string>> }
export const PRESETS: Preset[] = [
  { id: "analog-skyzone", name: "Analog + Skyzone", mods: ["analog"], config: { analog: { film: "Skyzone" } } },
];

export function presetOf(url: URL): Preset | null {
  return PRESETS.find((preset) => preset.id === url.searchParams.get("preset")) ?? null;
}

/** The stack site's starting selection: every mod in its bundle, or a preset's, and the removal of each installed legacy
 *  mod the bundle does not carry (an install cannot keep those). Releases and local builds stay. */
export function stackDefaults(choices: ReturnType<typeof stackChoices>, installed: InstalledMod[], preset: Preset | null = null) {
  const ids = new Set(choices.map(({ manifest }) => manifest.id));
  const legacy = (mod: InstalledMod) => !mod.release && !mod.local && !mod.incompatible;
  // what an install cannot keep as it is comes from the bundle, also when the preset does not name it
  const replaced = new Set(installed.filter((mod) => legacy(mod) || mod.incompatible).map((mod) => mod.id));
  return { selected: [...ids].filter((id) => !preset || preset.mods.includes(id) || replaced.has(id)),
    remove: installed.filter((mod) => !ids.has(mod.id) && legacy(mod)).map((mod) => mod.id) };
}
