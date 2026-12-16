import type { Bundle } from "#core/bundle.ts";
import type { InstalledMods } from "#core/mod/installed.ts";
import type { Origin, Origins } from "#core/mod/origins.ts";
import { githubModSource } from "#core/mod/source.ts";
import type { SelectedBuild } from "./mod-catalog.ts";

export function siteOrigin(bundle: Bundle): Origin {
  const git = bundle.meta.git ?? "";
  const commit = /^[a-f0-9]{7,40}$/.test(git) ? git : bundle.meta.version.match(/-([a-f0-9]{7,40})$/)?.[1];
  if (bundle.source === "local" || import.meta.env?.DEV) return { kind: "local", commit };
  const repo = import.meta.env?.VITE_TG_REPO;
  let repository: string | undefined;
  try { if (repo) repository = githubModSource(repo).url; } catch { repository = undefined; }
  const pull = Number(import.meta.env?.VITE_TG_PR);
  return { kind: "site", repository, commit, ...(Number.isSafeInteger(pull) && pull > 0
    ? { pull, title: import.meta.env?.VITE_TG_PR_TITLE?.slice(0, 300) } : {}) };
}

export function buildOrigin({ build, pull, ref }: SelectedBuild): Origin {
  return { kind: "build", repository: build.repository, commit: build.commit, run: build.run.id,
    ...(pull ? { pull: pull.number, title: pull.title } : {}), ...(ref ? { ref } : {}) };
}

export function installOrigins(bundle: Bundle, previous: InstalledMods | null, builds: SelectedBuild[],
  local: string[], replaced: string[]): Origins {
  const site = siteOrigin(bundle);
  const origins: Origins = { platform: site, mods: {} };
  for (const mod of previous?.mods ?? []) {
    const old = previous?.origins?.mods[mod.id];
    if (old && mod.local && !replaced.includes(mod.id)) origins.mods[mod.id] = old;
  }
  for (const id of local) origins.mods[id] = site;
  for (const selected of builds) {
    const origin = buildOrigin(selected);
    if (selected.build.mod) origins.mods[selected.build.mod.manifest.id] = origin;
    else {
      origins.platform = origin;
      for (const id of selected.mods) origins.mods[id] = origin;
    }
  }
  return origins;
}
