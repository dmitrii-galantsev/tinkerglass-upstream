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

/** The stack site's starting selection: every mod in its bundle, and the removal of each installed legacy mod
 *  the bundle does not carry (an install cannot keep those). Releases and local builds stay. */
export function stackDefaults(choices: ReturnType<typeof stackChoices>, installed: InstalledMod[]) {
  const ids = new Set(choices.map(({ manifest }) => manifest.id));
  return { selected: [...ids],
    remove: installed.filter((mod) => !ids.has(mod.id) && !mod.release && !mod.local && !mod.incompatible).map((mod) => mod.id) };
}
