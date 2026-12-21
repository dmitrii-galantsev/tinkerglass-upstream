import type { Bundle } from "#core/bundle.ts";
import type { InstalledMod, InstalledMods } from "#core/mod/installed.ts";
import { isCore, requiredIds, type Manifest } from "#core/mod/manifest.ts";
import { localBuildRelease } from "#core/mod/plan.ts";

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

/** The stack site's starting selection: every mod in its bundle, and the removal of each installed local or
 *  legacy mod the bundle does not carry (a plan cannot keep those). Marketplace releases stay. */
export function stackDefaults(choices: ReturnType<typeof stackChoices>, installed: InstalledMod[]) {
  const ids = new Set(choices.map(({ manifest }) => manifest.id));
  return { selected: [...ids],
    remove: installed.filter((mod) => !ids.has(mod.id) && (!!mod.local || (!mod.release && !mod.local))).map((mod) => mod.id) };
}

export function canPersistStack(snapshot: InstalledMods | null) {
  return !snapshot?.ram;
}

export async function stackRetention(bundle: Bundle, installed: InstalledMod) {
  const mod = stackChoices(bundle).find(({ manifest }) => manifest.id === installed.id);
  if (mod) {
    const release = await localBuildRelease(bundle, mod);
    if (release.sha256 === installed.local?.sha256) return release;
  }
  throw new Error(`${installed.id}: installed locally and not identical to this site's bundle. Choose a replacement, explicitly remove it, or enable untrusted mods in Developer settings to retain the installed files.`);
}
