// Build facts for the Build page, read once when the site is built: the bundle's own bundle.json
// (versions, maturity, sizes) and git history of each mod's directory. Without git every git field
// is null and the page shows "--"; nothing here is ever estimated.
import { execFileSync } from "node:child_process";
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { strFromU8, unzipSync } from "fflate";
import type { BundleMeta } from "../core/src/bundle.ts";
import { isCore, modMaturity } from "../core/src/mod/manifest.ts";

export interface ModFact {
  id: string; name: string; version: string; summary: string; maturity: string; core: boolean;
  size: number; files: number; path: string | null; updated: string | null; commits: number | null;
  settings: { key: string; label: string; type: string; def: string }[];
}
export interface CommitFact { sha: string; date: string; subject: string }
export interface Facts {
  version: string | null; sdk: string | null; git: string | null; built: string | null;
  bundleSize: number | null; mods: ModFact[]; commits: CommitFact[]; head: string | null;
}

export function buildFacts(repo: string, bundlePath: string): Facts {
  const git = (...args: string[]): string | null => {
    try { return execFileSync("git", ["-C", repo, ...args], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim(); }
    catch { return null; }
  };
  let meta: BundleMeta | null = null, bundleSize: number | null = null;
  if (existsSync(bundlePath)) {
    const zip = readFileSync(bundlePath);
    bundleSize = zip.length;
    const json = unzipSync(zip, { filter: (f) => f.name === "bundle.json" })["bundle.json"];
    if (json) meta = JSON.parse(strFromU8(json)) as BundleMeta;
  }
  const dirOf = (id: string) => {
    const dir = isCore(id) ? join("device/core", id.slice(5)) : join("mods", id);
    return existsSync(join(repo, dir)) ? dir : null;
  };
  const mods: ModFact[] = (meta?.mods ?? []).map(({ manifest, files }) => {
    const path = dirOf(manifest.id);
    const count = path ? git("rev-list", "--count", "HEAD", "--", path) : null;
    return {
      id: manifest.id, name: manifest.name, version: manifest.version, summary: manifest.summary,
      maturity: modMaturity(manifest), core: isCore(manifest.id),
      size: files.reduce((n, f) => n + f.size, 0), files: files.length, path,
      updated: (path && git("log", "-1", "--format=%cI", "--", path)) || null,
      commits: count && /^\d+$/.test(count) ? Number(count) : null,
      settings: Object.entries(manifest.config ?? {}).map(([key, f]) => ({ key, label: f.label, type: f.type, def: String(f.default) })),
    };
  });
  const commits = (git("log", "-12", "--format=%H%x09%cI%x09%s") ?? "").split("\n").filter(Boolean).map((line) => {
    const [sha, date, ...subject] = line.split("\t");
    return { sha, date, subject: subject.join("\t") };
  });
  return {
    version: meta?.version ?? null, sdk: meta?.sdk ?? null, git: meta?.git ?? null, built: meta?.built ?? null,
    bundleSize, mods, commits, head: git("rev-parse", "HEAD"),
  };
}
