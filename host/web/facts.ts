// Build facts for the Build page, read once when the site is built: the bundle's own bundle.json
// (versions, maturity, sizes) and git history of each mod's directory. Without git every git field
// is null and the page shows "--"; nothing here is ever estimated.
import { execFileSync } from "node:child_process";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { strFromU8, unzipSync } from "fflate";
import type { BundleMeta } from "../core/src/bundle.ts";
import { isCore, modMaturity } from "../core/src/mod/manifest.ts";

export interface ModFact {
  id: string; name: string; version: string; summary: string; maturity: string; core: boolean;
  size: number; files: number; path: string | null; updated: string | null; commits: number | null;
  settings: { key: string; label: string; type: string; def: string }[];
  last: CommitFact | null;
  /** where a mod built from its own repository (a checkout in mods-external) comes from */
  source: { url: string; ref: string | null; rev: string } | null;
}
export interface CommitFact {
  sha: string; short: string; date: string; author: string; subject: string; pr: number | null;
  /** the repository the commit (and its PR number) belongs to; null when git cannot tell */
  repo: string | null;
}
export interface Facts {
  version: string | null; sdk: string | null; git: string | null; built: string | null;
  bundleSize: number | null; mods: ModFact[]; commits: CommitFact[]; head: string | null;
  /** the repository the build comes from, https://github.com/owner/name, or null */
  repo: string | null;
}

const UPSTREAM = "https://github.com/tinkerglass-org/tinkerglass";
const FORMAT = "--format=%H%x09%h%x09%cI%x09%an%x09%s";
const commit = (line: string): CommitFact | null => {
  const [sha, short, date, author, ...rest] = line.split("\t");
  if (!/^[0-9a-f]{40}$/.test(sha ?? "")) return null;
  const subject = rest.join("\t");
  const pr = /\(#(\d+)\)$/.exec(subject)?.[1] ?? /^Merge pull request #(\d+)/.exec(subject)?.[1];
  return { sha, short, date, author, subject, pr: pr ? Number(pr) : null, repo: null };
};

/** https://github.com/owner/name from a git remote URL (https or ssh), else null */
export function githubUrl(remote: string | null | undefined): string | null {
  const m = /github\.com[:/]([\w.-]+)\/([\w.-]+?)(?:\.git)?\/?$/.exec(remote?.trim() ?? "");
  return m ? `https://github.com/${m[1]}/${m[2]}` : null;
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
  // the build puts a checkout in mods-external over the tracked mod with the same id (docs/dev.md)
  const externalDir = (id: string): string | null => {
    const root = join(repo, "mods-external");
    if (!existsSync(root)) return null;
    for (const name of readdirSync(root)) {
      try { if ((JSON.parse(readFileSync(join(root, name, "mod.json"), "utf8")) as { id?: string }).id === id) return join(root, name); }
      catch { /* not a mod checkout */ }
    }
    return null;
  };
  const pins = (() => { try { return (JSON.parse(readFileSync(join(repo, "stack.json"), "utf8")) as { mods?: Record<string, { url?: string; ref?: string; rev?: string }> }).mods ?? {}; } catch { return {}; } })();
  const dirOf = (id: string) => {
    const dir = isCore(id) ? join("device/core", id.slice(5)) : join("mods", id);
    return existsSync(join(repo, dir)) ? dir : null;
  };
  const mods: ModFact[] = (meta?.mods ?? []).map(({ manifest, files }) => {
    const ext = isCore(manifest.id) ? null : externalDir(manifest.id);
    if (ext) {
      const xgit = (...args: string[]): string | null => {
        try { return execFileSync("git", ["-C", ext, ...args], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim(); }
        catch { return null; }
      };
      const rev = xgit("rev-parse", "HEAD");
      const pin = pins[manifest.id];
      // a pin `refresh --local` took from a checkout has that folder as its origin
      const url = githubUrl(xgit("remote", "get-url", "origin")) ?? (pin?.rev === rev ? githubUrl(pin?.url) : null);
      const count = xgit("rev-parse", "--is-shallow-repository") === "false" ? xgit("rev-list", "--count", "HEAD") : null;
      const last = commit(xgit("log", "-1", FORMAT) ?? "");
      return {
        id: manifest.id, name: manifest.name, version: manifest.version, summary: manifest.summary,
        maturity: modMaturity(manifest), core: false,
        size: files.reduce((n, f) => n + f.size, 0), files: files.length, path: null,
        updated: last?.date ?? null, commits: count && /^\d+$/.test(count) ? Number(count) : null,
        last: last ? { ...last, repo: url } : null,
        settings: Object.entries(manifest.config ?? {}).map(([key, f]) => ({ key, label: f.label, type: f.type, def: String(f.default) })),
        source: url && rev ? { url, ref: pin?.rev === rev ? pin.ref ?? null : null, rev } : null,
      };
    }
    const path = dirOf(manifest.id);
    const count = path ? git("rev-list", "--count", "HEAD", "--", path) : null;
    return {
      id: manifest.id, name: manifest.name, version: manifest.version, summary: manifest.summary,
      maturity: modMaturity(manifest), core: isCore(manifest.id),
      size: files.reduce((n, f) => n + f.size, 0), files: files.length, path,
      updated: (path && git("log", "-1", "--format=%cI", "--", path)) || null,
      commits: count && /^\d+$/.test(count) ? Number(count) : null,
      last: path ? commit(git("log", "-1", FORMAT, "--", path) ?? "") : null,
      settings: Object.entries(manifest.config ?? {}).map(([key, f]) => ({ key, label: f.label, type: f.type, def: String(f.default) })),
      source: null,
    };
  });
  const remotes = (git("remote") ?? "").split("\n").filter(Boolean).map((name) => ({ name, url: githubUrl(git("remote", "get-url", name)) }));
  const repoUrl = githubUrl(process.env.VITE_TG_REPO) ?? remotes.find((r) => r.name === "upstream-fork")?.url ?? remotes.find((r) => r.name === "origin")?.url ?? null;
  // a commit on the upstream project's main is upstream's (its PR numbers too); one that is not is the build's own,
  // and without an upstream remote (a CI clone) git cannot tell, so the repository stays unknown
  const upstream = remotes.find((r) => r.url === UPSTREAM && r.url !== repoUrl && git("rev-parse", "--verify", "-q", `${r.name}/main`));
  const place = (c: CommitFact | null): CommitFact | null => {
    if (!c) return c;
    if (!upstream) return { ...c, repo: repoUrl && repoUrl !== UPSTREAM ? null : repoUrl };
    const inUpstream = git("merge-base", "--is-ancestor", c.sha, `${upstream.name}/main`) !== null;
    return { ...c, repo: inUpstream ? UPSTREAM : repoUrl };
  };
  for (const m of mods) if (!m.source) m.last = place(m.last);
  const commits = (git("log", "-12", FORMAT) ?? "").split("\n").map((l) => place(commit(l))).filter((c) => !!c);
  return {
    version: meta?.version ?? null, sdk: meta?.sdk ?? null, git: meta?.git ?? null, built: meta?.built ?? null,
    bundleSize, mods, commits, head: git("rev-parse", "HEAD"), repo: repoUrl,
  };
}
