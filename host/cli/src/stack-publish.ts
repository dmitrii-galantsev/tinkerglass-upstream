// tg dev stack tracks | apply | sync | squash | release | site: the steps between a finished branch and
// a published build. Host details (fork checkouts, the site's host, its paths, extra privacy patterns)
// live in stack.publish.json, untracked: this repository is public. Everything that pushes, tags or
// publishes only prints its plan unless --confirm is given.
import { execFileSync, spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync, copyFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, join, matchesGlob, relative, resolve } from "node:path";
import { mergeManifest } from "./stack-json.ts";
import { assertOwn, forkUrl, hitsText, modUrl, ownerOf, privacyPatterns, scanCommits } from "./stack-src.ts";
import { git, readStack, STACK_FILE, type Stack } from "./stock.ts";

export const PUBLISH_FILE = "stack.publish.json";

/** stack.publish.json: this machine's view of where each track lives and where the site goes. */
export interface PublishConfig {
  /** per mod: the checkout of its repository (relative to the worktree's parent is fine) and, for a mod
   *  kept in the tree (mods/<id>), the fork branch it is synced from */
  tracks?: Record<string, { repo?: string; branch?: string; asset?: string; skip?: string[] }>;
  /** platform branches to show, and the remote that is the fork (default: the remote whose URL is stack.json's fork) */
  platform?: { branches?: string[]; remote?: string };
  site?: SiteConfig;
  /** the goggles pair `tracks --goggles` asks by default */
  goggles?: string;
  /** `scrub`: word to its replacement, for the words site.privacy forbids (device ids, host names) */
  scrub?: Record<string, string>;
}
export interface SiteConfig {
  url: string;
  /** ssh target of the web host */
  ssh?: string;
  /** remote paths; {rev} is the build's short commit */
  stage?: string; www?: string; backup?: string; nginx?: string;
  /** addresses the site's name is checked at (curl --resolve) */
  addresses?: string[];
  /** where builds and stages are kept on this machine */
  work?: string;
  /** extra regular expressions no published byte may match (host names, device ids) */
  privacy?: string[];
  /** words the site and bundles must not name (retired mods), and paths that must be gone */
  gone?: string[]; gonePaths?: string[];
  /** mods whose source is published beside the platform's: id to checkout */
  sources?: Record<string, string>;
  /** the platform repository the site links to */
  repoUrl?: string;
  /** mods in the field bundle */
  mods?: string[];
}

export interface Exec { (cmd: string, args: string[], opts?: { cwd?: string; env?: Record<string, string>; input?: string }): { code: number; out: string; err: string } }
export const exec: Exec = (cmd, args, opts = {}) => {
  const r = spawnSync(cmd, args, { cwd: opts.cwd, encoding: "utf8", input: opts.input, env: { ...process.env, ...opts.env }, stdio: [opts.input === undefined ? "ignore" : "pipe", "pipe", "pipe"], maxBuffer: 1 << 28 });
  return { code: r.status ?? 1, out: (r.stdout ?? "").trim(), err: (r.stderr ?? "").trim() };
};
const GH = () => process.env.TG_GH ?? "gh";
const tryGit = (cwd: string, ...args: string[]) => { try { return git(cwd, ...args); } catch { return null; } };
const short = (s?: string | null) => s ? s.slice(0, 8) : "-";

/** `git -c` arguments for commits the tool makes in a mod's checkout: the platform worktree's identity, as a mod checkout's
 *  own may be another (a work address) that the fork would publish. Refused when it matches the privacy patterns. */
export function stackIdentity(root: string): string[] {
  const ident = /^(.*) <([^>]*)> \d+ [+-]\d{4}$/.exec(tryGit(root, "var", "GIT_AUTHOR_IDENT") ?? "");
  if (!ident) throw new Error(`no user.name and user.email in ${root}: the commits in mod checkouts take that identity`);
  const [, name, email] = ident;
  const hit = privacyPatterns(root).exec(`${name} <${email}>`);
  if (hit) throw new Error(`the identity of ${root}, ${name} <${email}>, matches a privacy pattern (${hit[0]}): set another before committing`);
  return ["-c", `user.name=${name}`, "-c", `user.email=${email}`];
}
const slug = (url: string) => /github\.com[/:]([^/]+\/[^/.]+)/.exec(url)?.[1] ?? url;

export function readPublish(root: string): PublishConfig {
  const f = join(root, PUBLISH_FILE);
  return existsSync(f) ? JSON.parse(readFileSync(f, "utf8")) as PublishConfig : {};
}
const need = (root: string): Stack => {
  const s = readStack(root);
  if (!s) throw new Error(`no ${STACK_FILE} in ${root}`);
  return s;
};
const repoDir = (root: string, p: string) => resolve(dirname(root), p.startsWith("../") ? p.slice(3) : p);
const lsRemote = (url: string): Map<string, string> => {
  const out = tryGit(".", "ls-remote", url);
  return new Map((out ?? "").split("\n").filter(Boolean).map((l) => l.split("\t").reverse() as [string, string]));
};
const sha256 = (b: Buffer | Uint8Array) => createHash("sha256").update(b).digest("hex");

// ---------- tracks ----------

export interface TrackRow {
  id: string;
  kind: "pin" | "tree" | "platform";
  version?: string;
  /** what the build uses: stack.json's pin, or this tree's commit for the platform */
  pin?: string | null;
  fork?: string | null; forkBranch?: string | null; forkTip?: string | null;
  local?: { path: string; branch: string | null; head: string; dirty: number } | null;
  tag?: string | null; tagRev?: string | null;
  asset?: string | null;
  site?: { version?: string | null; sha?: string | null } | null;
  goggles?: string | null;
  flags: string[];
}

export interface SiteState { version: string | null; rev: string | null; sums: Map<string, string>; versions: Map<string, string> }

/** The site's files index and SHA256SUMS: what it serves, without downloading a zip. */
export function siteState(url: string, x: Exec = exec): SiteState | null {
  const get = (p: string) => { const r = x("curl", ["-fsS", "--max-time", "20", `${url.replace(/\/$/, "")}/${p}`]); return r.code === 0 ? r.out : null; };
  const index = get("files/index.html"), sums = get("files/SHA256SUMS");
  if (index === null || sums === null) return null;
  const version = /<title>TinkerGlass (\S+) files<\/title>/.exec(index)?.[1] ?? null;
  const versions = new Map([...index.matchAll(/<a href="mods\/([a-z0-9_]+)\.zip">[^<]*<\/a><\/td><td>([^<]+)<\/td>/g)].map((m) => [m[1], m[2]] as [string, string]));
  const map = new Map(sums.split("\n").filter(Boolean).map((l) => { const [h, n] = l.split(/\s+/, 2); return [n, h] as [string, string]; }));
  return { version, rev: version ? /-([0-9a-f]{8})$/.exec(version)?.[1] ?? null : null, sums: map, versions };
}

/** sha256 of a GitHub release asset, from the API (no download); null when the release or asset is missing */
export function releaseAsset(repo: string, tag: string, name: string, x: Exec = exec): string | null {
  const r = x(GH(), ["api", `repos/${repo}/releases/tags/${encodeURIComponent(tag)}`, "--jq", `.assets[] | select(.name == "${name}") | .digest`]);
  return r.code === 0 && r.out.startsWith("sha256:") ? r.out.slice(7) : null;
}

function goggleMods(pair: string, root: string, x: Exec): Map<string, string> & { build?: string } {
  const r = x(process.execPath, [join(root, "bin/tg.js"), "--goggles", pair, "status", "--json"], { cwd: root });
  const m = new Map<string, string>() as Map<string, string> & { build?: string };
  if (r.code !== 0) throw new Error(`tg --goggles ${pair} status: ${r.err || r.out}`.slice(0, 300));
  const s = JSON.parse(r.out).status as { version?: string; mods?: { id: string; version: string }[] } | null;
  for (const mod of s?.mods ?? []) m.set(mod.id, mod.version);
  m.build = s?.version;
  return m;
}

const versionAt = (repo: string, rev: string, path = "mod.json") => {
  const t = tryGit(repo, "show", `${rev}:${path}`);
  return t ? (JSON.parse(t) as { version: string }).version : null;
};

/** Which way a pin and its fork branch's tip differ, read in a repository that may hold both. */
export function pinVsTip(repo: string, pin: string, tip: string, id: string): string {
  const has = (rev: string) => tryGit(repo, "cat-file", "-e", `${rev}^{commit}`) !== null;
  if (!existsSync(repo) || !has(pin) || !has(tip)) return "pin differs from fork branch";
  if (tryGit(repo, "merge-base", "--is-ancestor", tip, pin) !== null) return `pin ahead of fork branch (push ${id})`;
  if (tryGit(repo, "merge-base", "--is-ancestor", pin, tip) !== null) return "pin behind fork branch";
  return "pin off fork branch";
}

/** 1, 0 or -1 for versions such as 0.5.12 or 0.7.0+tg.21: number by number, a word by its text. */
export function compareVersions(a: string, b: string): number {
  const pa = a.split(/[.+-]/), pb = b.split(/[.+-]/);
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const x = pa[i] ?? "", y = pb[i] ?? "";
    if (x === y) continue;
    if (/^\d+$/.test(x) && /^\d+$/.test(y)) return Number(x) > Number(y) ? 1 : -1;
    return x > y ? 1 : -1;
  }
  return 0;
}

export interface TracksOptions { exec?: Exec; goggles?: string; site?: boolean; fetch?: boolean }

/** One row per track: platform branches, mods pinned to a fork branch, mods kept in the tree. */
/** The remote that is the owner's fork: stack.publish.json's platform.remote, else the one whose URL is stack.json's fork. */
export const forkRemote = (root: string, stack: Stack, cfg: PublishConfig): string | null => cfg.platform?.remote ?? (tryGit(root, "remote", "-v") ?? "").split("\n").map((l) => l.split(/\s+/))
  .find(([, u]) => stack.fork && u?.replace(/\.git$/, "") === stack.fork.replace(/\.git$/, ""))?.[0] ?? null;

export function tracks(root: string, opts: TracksOptions = {}): TrackRow[] {
  const x = opts.exec ?? exec, stack = need(root), cfg = readPublish(root);
  const site = opts.site !== false && cfg.site?.url ? siteState(cfg.site.url, x) : null;
  const pair = opts.goggles ?? null;
  const gog = pair ? goggleMods(pair, root, x) : null;
  const rows: TrackRow[] = [];
  const own = stack.fork ? ownerOf(stack.fork) : null;

  // platform
  const remote = forkRemote(root, stack, cfg);
  if (remote && opts.fetch !== false) tryGit(root, "fetch", "-q", remote);
  const branches = cfg.platform?.branches ?? [git(root, "rev-parse", "--abbrev-ref", "HEAD")];
  for (const b of branches) {
    const head = tryGit(root, "rev-parse", "--verify", "-q", `refs/heads/${b}`);
    const tip = remote ? tryGit(root, "rev-parse", "--verify", "-q", `refs/remotes/${remote}/${b}`) : null;
    const wt = (tryGit(root, "worktree", "list", "--porcelain") ?? "").split("\n\n").map((blk) => ({ path: /^worktree (.*)$/m.exec(blk)?.[1], branch: /^branch refs\/heads\/(.*)$/m.exec(blk)?.[1] }))
      .find((w) => w.branch === b)?.path ?? null;
    const dirty = wt ? (tryGit(wt, "status", "--porcelain", "--untracked-files=no") ?? "").split("\n").filter(Boolean).length : 0;
    const flags: string[] = [];
    if (!head) flags.push("no local branch");
    if (head && tip && head !== tip) flags.push(tryGit(root, "merge-base", "--is-ancestor", head, tip) !== null ? "behind fork" : "unpushed");
    if (head && !tip) flags.push("not on fork");
    if (dirty) flags.push("dirty");
    const siteRev = site?.rev ?? null;
    if (site && head && siteRev && !head.startsWith(siteRev)) flags.push(`site serves ${siteRev}`);
    if (gog?.build && head && !gog.build.includes(head.slice(0, 8))) flags.push(`goggles run ${gog.build}`);
    rows.push({ id: b, kind: "platform", pin: head, fork: stack.fork ?? null, forkBranch: b, forkTip: tip,
      local: wt && head ? { path: wt, branch: b, head, dirty } : null, site: site ? { version: site.version, sha: null } : null, goggles: gog?.build ?? null, flags });
  }

  // mods: pinned to a branch of the fork, or kept in the tree with a fork repository named in stack.publish.json
  const ids = new Set([...Object.entries(stack.mods).filter(([, m]) => own && ownerOf(m.url) === own).map(([id]) => id), ...Object.keys(cfg.tracks ?? {})]);
  for (const id of [...ids].sort()) {
    const pinned = stack.mods[id] && own && ownerOf(stack.mods[id].url) === own ? stack.mods[id] : null;
    const t = cfg.tracks?.[id] ?? {};
    const url = pinned?.url ?? forkUrl(stack, modUrl(root, id));
    const branch = t.branch ?? pinned?.track ?? null;
    const repo = t.repo ? repoDir(root, t.repo) : null;
    const refs = url ? lsRemote(url) : new Map<string, string>();
    const tip = branch ? refs.get(`refs/heads/${branch}`) ?? null : null;
    const inTree = !pinned && existsSync(join(root, "mods", id, "mod.json"));
    const version = pinned ? (repo ? versionAt(repo, pinned.rev) : null) ?? versionAt(join(root, "mods-external", id), "HEAD")
      : inTree ? (JSON.parse(readFileSync(join(root, "mods", id, "mod.json"), "utf8")) as { version: string }).version : null;
    const tag = version ? `v${version}` : null;
    const tagRev = tag ? refs.get(`refs/tags/${tag}^{}`) ?? refs.get(`refs/tags/${tag}`) ?? null : null;
    let local: TrackRow["local"] = null;
    if (repo && existsSync(repo)) {
      const head = git(repo, "rev-parse", "HEAD");
      local = { path: repo, branch: tryGit(repo, "symbolic-ref", "--short", "-q", "HEAD"), head,
        dirty: (tryGit(repo, "status", "--porcelain", "--untracked-files=no") ?? "").split("\n").filter(Boolean).length };
      // a checkout on another branch only lends its objects
      if (branch && local.branch !== branch) local = null;
    }
    const assetName = t.asset ?? "tinkerglass-mod.zip";
    const asset = url && tag && tagRev ? releaseAsset(slug(url), tag, assetName, x) : null;
    const siteSha = site?.sums.get(`mods/${id}.zip`) ?? null;
    const flags: string[] = [];
    const known = (repo: string | null, rev: string) => !!repo && tryGit(repo, "cat-file", "-e", `${rev}^{commit}`) !== null;
    if (pinned && tip && pinned.rev !== tip) flags.push(pinVsTip(repo ?? join(root, "mods-external", id), pinned.rev, tip, id));
    if (branch && !tip) flags.push("no fork branch");
    if (local && tip && local.head !== tip) {
      if (!known(repo, tip)) flags.push("fork tip not fetched");
      else flags.push(tryGit(repo!, "merge-base", "--is-ancestor", local.head, tip) !== null ? "local behind fork" : "unpushed");
    }
    if (local?.dirty) flags.push("dirty");
    const forkVersion = inTree && tip && repo && known(repo, tip) ? versionAt(repo, tip) : null;
    if (forkVersion && version && forkVersion !== version)
      flags.push(compareVersions(version, forkVersion) > 0 ? `tree ahead of fork (fork has ${forkVersion})` : `tree behind fork (${forkVersion})`);
    if (tag && !tagRev) flags.push("no release tag");
    const source = pinned?.rev ?? tip;
    if (tagRev && source && tagRev !== source && repo && known(repo, tagRev) && known(repo, source)
      && tryGit(repo, "diff", "--quiet", tagRev, source, "--", ".", ":!README.md", ":!docs") === null) flags.push("version not bumped");
    if (tagRev && !asset) flags.push("no release asset");
    if (asset && siteSha && asset !== siteSha) flags.push("asset differs from site");
    const siteVersion = site?.versions.get(id) ?? null;
    if (site && version && siteVersion !== version) flags.push(siteVersion ? `site serves ${siteVersion}` : "not on site");
    const gv = gog?.get(id) ?? null;
    if (gog && version && gv !== version) flags.push(gv ? `goggles run ${gv}` : "not on goggles");
    rows.push({ id, kind: pinned ? "pin" : "tree", version: version ?? undefined, pin: pinned?.rev ?? null, fork: url, forkBranch: branch, forkTip: tip,
      local, tag, tagRev, asset, site: site ? { version: siteVersion, sha: siteSha } : null, goggles: gv, flags });
  }
  return rows;
}

export function tracksTable(rows: TrackRow[]): string {
  const head = ["track", "kind", "version", "pin", "fork tip", "local", "tag", "site", "goggles", "flags"];
  const body = rows.map((r) => [r.id, r.kind, r.version ?? "", short(r.pin), short(r.forkTip), r.local ? `${short(r.local.head)}${r.local.dirty ? "*" : ""}` : "-",
    r.tag ? (r.tagRev ? `${r.tag} ${short(r.tagRev)}` : `${r.tag} (none)`) : "-", r.site ? (r.kind === "platform" ? r.site.version ?? "?" : r.site.version ?? "-") : "?",
    r.goggles ?? (r.kind === "platform" ? "" : ""), r.flags.join(", ") || "ok"]);
  const w = head.map((h, i) => Math.max(h.length, ...body.map((b) => b[i].length)));
  return [head, ...body].map((l) => l.map((c, i) => c.padEnd(w[i])).join("  ").trimEnd()).join("\n");
}

// ---------- apply: a platform branch onto this branch, commit by commit ----------

export interface ApplyStep { sha: string; subject: string; state: "present" | "pending" | "applied" | "empty" | "conflict"; files?: string[]; error?: string }

/** Cherry-pick the commits of `branch` that this branch lacks, oldest first. A commit is here when its patch id is, or when a
 *  commit of this branch has its author, author date and subject: a rebase that resolved a conflict changes the patch id but
 *  not those. Without confirm: the plan. A conflict puts the branch back where it started and names the commit and files. */
export function applyBranch(root: string, branch: string, opts: { base?: string; confirm?: boolean } = {}): ApplyStep[] {
  const head = git(root, "rev-parse", "HEAD");
  const limit = opts.base ?? git(root, "merge-base", head, branch);
  const lines = (tryGit(root, "cherry", head, branch, limit) ?? "").split("\n").filter(Boolean);
  const identity = (rev: string) => git(root, "log", "-1", "--format=%an <%ae> %at %s", rev);
  const here = new Set((tryGit(root, "log", "--format=%an <%ae> %at %s", head, "--not", branch) ?? "").split("\n").filter(Boolean));
  const steps: ApplyStep[] = lines.map((l) => {
    const [mark, sha] = l.split(" ");
    return { sha, subject: git(root, "log", "-1", "--format=%s", sha), state: mark === "-" || here.has(identity(sha)) ? "present" : "pending" };
  });
  if (!opts.confirm || !steps.some((s) => s.state === "pending")) return steps;
  if (git(root, "status", "--porcelain", "--untracked-files=no")) throw new Error("the tree has uncommitted changes; commit them first");
  for (const s of steps.filter((s) => s.state === "pending")) {
    const r = exec("git", ["-C", root, "cherry-pick", "--allow-empty", "--keep-redundant-commits", s.sha], { env: { GIT_EDITOR: "true" } });
    if (r.code === 0) {
      const empty = git(root, "rev-parse", "HEAD^{tree}") === git(root, "rev-parse", "HEAD^^{tree}");
      if (empty) { git(root, "reset", "-q", "--soft", "HEAD^"); s.state = "empty"; } else s.state = "applied";
      continue;
    }
    s.files = (tryGit(root, "diff", "--name-only", "--diff-filter=U") ?? "").split("\n").filter(Boolean);
    if (!s.files.length) s.error = r.err.split("\n").filter(Boolean).slice(-3).join(" ");
    s.state = "conflict";
    tryGit(root, "cherry-pick", "--abort");
    git(root, "reset", "-q", "--hard", head);
    for (const t of steps) if (t.state === "applied" || t.state === "empty") t.state = "pending";
    break;
  }
  return steps;
}

// ---------- sync: a mod kept in the tree, from its fork ----------

export interface SyncPlan { id: string; from: string; to: string; version: { tree: string; fork: string }; files: string[]; applies: boolean; detail?: string;
  manifest: "same" | "patched" | "rewritten"; assets?: { asset: string; changed: boolean }[]; commit?: string; writeBack?: WriteBack | null }

export interface WriteBack { commit: string; branch: string | null; moved: boolean; detail: string }

/** A commit on `to` in the mod's checkout holding `files` as they are here, without touching its working tree. Its branch
 *  moves only when nobody holds it elsewhere: not checked out, or checked out clean at `to`. Null when nothing differs. */
export function writeBack(repo: string, to: string, branch: string | null, files: { path: string; abs: string }[], message: string, identity: string[] = []): WriteBack | null {
  if (!files.length) return null;
  const tmp = mkdtempSync(join(tmpdir(), "tg-writeback-"));
  const env = { GIT_INDEX_FILE: join(tmp, "index") };
  const g = (...a: string[]) => { const r = exec("git", ["-C", repo, ...a], { env }); if (r.code) throw new Error(`git ${a.join(" ")}: ${r.err}`); return r.out; };
  let commit: string;
  try {
    g("read-tree", to);
    for (const f of files) g("update-index", "--add", "--cacheinfo", `100644,${g("hash-object", "-w", f.abs)},${f.path}`);
    const tree = g("write-tree");
    if (tree === git(repo, "rev-parse", `${to}^{tree}`)) return null;
    commit = git(repo, ...identity, "commit-tree", tree, "-p", to, "-m", message);
  } finally { rmSync(tmp, { recursive: true, force: true }); }
  const push = `git -C ${repo} push fork ${short(commit)}:refs/heads/${branch ?? "<branch>"}`;
  if (!branch) return { commit, branch, moved: false, detail: `no fork branch named for it: ${push}` };
  const head = tryGit(repo, "rev-parse", "--verify", "-q", `refs/heads/${branch}`);
  const wt = (tryGit(repo, "worktree", "list", "--porcelain") ?? "").split("\n\n").find((b) => b.includes(`\nbranch refs/heads/${branch}`))?.match(/^worktree (.*)$/m)?.[1];
  if (head && head !== to) return { commit, branch, moved: false, detail: `${branch} is at ${short(head)}, not ${short(to)}: not moved; ${push}` };
  if (wt) {
    if (tryGit(wt, "status", "--porcelain", "--untracked-files=no")) return { commit, branch, moved: false, detail: `${wt} has uncommitted changes: ${branch} not moved; ${push}` };
    git(wt, "merge", "-q", "--ff-only", commit);
  } else git(repo, "update-ref", `refs/heads/${branch}`, commit, head ?? "");
  return { commit, branch, moved: true, detail: `${branch} moved to ${short(commit)}; push it: ${push}` };
}

/** Bring mods/<id> from fork commit `base` (default: the tag of the tree's version) to `to` by applying that
 *  diff, then rebuild the committed web pages (gui.html, viewer.html) here, where the platform's tsconfig applies. */
export async function syncMod(root: string, id: string, opts: { repo?: string; to?: string; base?: string; confirm?: boolean } = {}): Promise<SyncPlan> {
  const cfg = readPublish(root), t = cfg.tracks?.[id] ?? {};
  const repo = opts.repo ? resolve(opts.repo) : t.repo ? repoDir(root, t.repo) : null;
  if (!repo || !existsSync(repo)) throw new Error(`no checkout of ${id}: pass --repo=<checkout> or set tracks.${id}.repo in ${PUBLISH_FILE}`);
  const dir = join(root, "mods", id);
  if (!existsSync(join(dir, "mod.json"))) throw new Error(`mods/${id} is not in this tree`);
  const treeVersion = (JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { version: string }).version;
  const to = git(repo, "rev-parse", opts.to ?? (t.branch ? (tryGit(repo, "rev-parse", "--verify", "-q", `refs/remotes/fork/${t.branch}`) ?? t.branch) : "HEAD"));
  const from = git(repo, "rev-parse", opts.base ?? `refs/tags/v${treeVersion}^{commit}`);
  const forkVersion = versionAt(repo, to) ?? "?";
  const json = (s: string | null) => s === null ? null : JSON.parse(s) as Record<string, unknown>;
  const before = json(tryGit(repo, "show", `${from}:mod.json`)), after = json(tryGit(repo, "show", `${to}:mod.json`));
  // a file the fork's mod.json names (assets, images, icon) is part of the mod even where the tree never had it or sync would skip it
  const named = [after?.assets, after?.images, after?.icon].flatMap((v) => Array.isArray(v) ? v : typeof v === "string" ? [v] : []).filter((g): g is string => typeof g === "string");
  const atTo = (tryGit(repo, "ls-tree", "-r", "--name-only", to) ?? "").split("\n").filter(Boolean);
  const needed = atTo.filter((f) => named.some((g) => matchesGlob(f, g)));
  const missing = needed.filter((f) => !existsSync(join(dir, f)));
  const skip = [":!.github", ":!.gitignore", ":!LICENSE", ":!NOTICE", ":!THIRD-PARTY-NOTICES", ":!mod.json", ...(t.skip ?? []).map((f) => `:!${f}`)]
    .filter((p) => !needed.includes(p.slice(2)));
  skip.push(...missing.map((f) => `:!${f}`));
  // a file the fork changes that the tree never carried (the fork's own tests, CI) is left out
  const absent = (tryGit(repo, "diff", "--name-status", "--no-renames", "--diff-filter=MD", from, to, "--", ".", ...skip) ?? "").split("\n").filter(Boolean)
    .map((l) => l.split("\t")[1]).filter((f) => !existsSync(join(dir, f)));
  skip.push(...absent.map((f) => `:!${f}`));
  const tmp = mkdtempSync(join(tmpdir(), "tg-sync-")), pf = join(tmp, "p.diff");
  const patch = (...paths: string[]) => writeFileSync(pf, execFileSync("git", ["-C", repo, "diff", "--binary", "--no-renames", from, to, "--", ...paths], { maxBuffer: 1 << 28 }));
  const applies = (...how: string[]) => exec("git", ["-C", root, "apply", "--check", ...how, `--directory=mods/${id}`, pf]).code === 0;
  // a change the platform made to the tree's copy too would fail to apply a second time
  const present = (tryGit(repo, "diff", "--name-only", "--no-renames", "--diff-filter=M", from, to, "--", ".", ...skip) ?? "").split("\n").filter(Boolean)
    .filter((f) => { patch(f); return !applies() && applies("-R"); });
  skip.push(...present.map((f) => `:!${f}`));
  patch(".", ...skip);
  const empty = readFileSync(pf).length === 0;
  const files = [...(tryGit(repo, "diff", "--name-only", "--no-renames", from, to, "--", ".", ...skip) ?? "").split("\n").filter(Boolean), ...missing];
  const check = empty ? { code: 0, err: "" } : exec("git", ["-C", root, "apply", "--check", "--3way", `--directory=mods/${id}`, pf]);
  // with --check, a three-way merge that conflicts still exits 0
  const conflicts = check.code !== 0 || / with conflicts/.test(check.err);
  // the in-tree manifest is formatted its own way: a change of plain values is made in place, anything else rewrites it
  const hereText = readFileSync(join(dir, "mod.json"), "utf8"), here = json(hereText)!;
  const keys = [...new Set([...Object.keys(before ?? {}), ...Object.keys(after ?? {})])].filter((k) => JSON.stringify(before?.[k]) !== JSON.stringify(after?.[k]));
  let manifestText = hereText;
  let manifest: SyncPlan["manifest"] = "same";
  for (const k of keys) {
    const want = after?.[k];
    if (JSON.stringify(here[k]) === JSON.stringify(want)) continue;
    const re = new RegExp(`("${k}"\\s*:\\s*)${JSON.stringify(here[k])?.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}`);
    if (manifest !== "rewritten" && ["string", "number", "boolean"].includes(typeof want) && ["string", "number", "boolean"].includes(typeof here[k]) && re.test(manifestText)) {
      manifestText = manifestText.replace(re, (_m, p: string) => p + JSON.stringify(want)); manifest = "patched";
    } else manifest = "rewritten";
  }
  if (manifest === "rewritten") manifestText = (tryGit(repo, "show", `${to}:mod.json`) ?? "") + "\n";
  const plan: SyncPlan = { id, from, to, version: { tree: treeVersion, fork: forkVersion }, files: [...files, ...(manifest !== "same" ? ["mod.json"] : [])],
    applies: !conflicts, detail: [conflicts ? check.err.split("\n").slice(-4).join("\n") : "", absent.length ? `left out (not in the tree): ${absent.join(", ")}` : "",
      present.length ? `already in the tree: ${present.join(", ")}` : "",
      missing.length ? `brought along (mod.json names them, the tree lacked them): ${missing.join(", ")}` : ""].filter(Boolean).join("\n") || undefined, manifest };
  if (!opts.confirm) { rmSync(tmp, { recursive: true, force: true }); return plan; }
  const refuse = (why: string) => { rmSync(tmp, { recursive: true, force: true }); return new Error(why); };
  if (!plan.applies) throw refuse(`the fork's change does not apply to mods/${id}:\n${plan.detail}`);
  if (git(root, "status", "--porcelain", "--untracked-files=no")) throw refuse("the tree has uncommitted changes; commit them first");
  const start = git(root, "rev-parse", "HEAD");
  try {
    if (!empty) git(root, "apply", "--3way", "--index", `--directory=mods/${id}`, pf);
    for (const f of missing) {
      const mode = /^(\d+) /.exec(git(repo, "ls-tree", to, "--", f))?.[1];
      mkdirSync(dirname(join(dir, f)), { recursive: true });
      writeFileSync(join(dir, f), execFileSync("git", ["-C", repo, "show", `${to}:${f}`], { maxBuffer: 1 << 28 }), { mode: mode === "100755" ? 0o755 : 0o644 });
    }
    if (manifest !== "same") writeFileSync(join(dir, "mod.json"), manifestText);
    const { writeGui, writeViewer } = await import("./genviewer.ts");
    const assets = [];
    if (existsSync(join(dir, "web/gui/main.ts"))) { const r = await writeGui(dir, root); assets.push({ asset: relative(root, r.asset), changed: r.changed }); }
    if (existsSync(join(dir, "web/viewer/main.ts"))) { const r = await writeViewer(dir, root); assets.push({ asset: relative(root, r.asset), changed: r.changed }); }
    plan.assets = assets;
    // the fork carries the pages as the platform builds them, or the two copies drift
    plan.writeBack = writeBack(repo, to, t.branch ?? null, assets.map((x) => ({ path: relative(dir, resolve(root, x.asset)), abs: resolve(root, x.asset) })),
      `${id}: rebuild ${assets.map((x) => basename(x.asset)).join(" and ")} on the platform`, assets.length ? stackIdentity(root) : []);
    git(root, "add", "-A", "--", `mods/${id}`);
    if (!git(root, "diff", "--cached", "--name-only")) return plan;
    const name = (JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { name: string }).name;
    git(root, "commit", "-q", "-m", `mods: sync ${name} ${forkVersion}`.slice(0, 72),
      "-m", `The in-tree copy follows ${slug(t.branch ? forkUrl(need(root), modUrl(root, id)) ?? "" : repo)} at ${short(plan.writeBack?.commit ?? to)}; web pages rebuilt here.`);
    plan.commit = git(root, "rev-parse", "HEAD");
  } catch (e) {
    git(root, "reset", "-q", "--hard", start);
    throw e;
  } finally { rmSync(tmp, { recursive: true, force: true }); }
  return plan;
}

// ---------- version: one mod version, everywhere it is asserted ----------

export interface VersionEdit { file: string; lines: number[] }
export interface VersionPlan { id: string; repo: string; from: string; to: string; edits: VersionEdit[]; readme?: string[]; commit?: string }

const escapeRe = (s: string) => s.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
/** the exact version, not a longer one it is part of (0.8.1 is not 0.8.10 or 10.8.1) */
const versionRe = (v: string) => new RegExp(`(?<![0-9A-Za-z.+-])${escapeRe(v)}(?![0-9A-Za-z+-]|\\.[0-9])`, "g");

/** Replace `from` by `to` in every tracked file of `dir` that names it (mod.json, tests, headers, the README's status
 *  line); a changelog keeps its history. Without write: the files and lines it would change. */
function versionEdits(dir: string, from: string, to: string, write: boolean): VersionEdit[] {
  const files = (tryGit(dir, "grep", "-l", "-F", "-e", from, "HEAD", "--") ?? "").split("\n").filter(Boolean).map((f) => f.replace(/^HEAD:/, ""))
    .filter((f) => !/(^|\/)CHANGELOG[^/]*$/i.test(f));
  const edits: VersionEdit[] = [];
  for (const file of files) {
    const text = readFileSync(join(dir, file), "utf8");
    const lines = text.split("\n").flatMap((l, i) => versionRe(from).test(l) ? [i + 1] : []);
    if (!lines.length) continue;
    edits.push({ file, lines });
    if (write) writeFileSync(join(dir, file), text.replace(versionRe(from), to));
  }
  return edits;
}

const checkoutOf = (root: string, id: string, repo?: string) => {
  const t = readPublish(root).tracks?.[id] ?? {};
  const dir = repo ? resolve(repo) : t.repo ? repoDir(root, t.repo) : null;
  if (!dir || !existsSync(dir)) throw new Error(`no checkout of ${id}: pass --repo=<checkout> or set tracks.${id}.repo in ${PUBLISH_FILE}`);
  return dir;
};

/** Set mod `id`'s version in its checkout and commit it. The README's status line is shown: its words are the author's. */
export function setVersion(root: string, id: string, version: string, opts: { repo?: string; message?: string; confirm?: boolean } = {}): VersionPlan {
  const repo = checkoutOf(root, id, opts.repo);
  const from = versionAt(repo, "HEAD");
  if (!from) throw new Error(`${repo} has no mod.json at HEAD`);
  if (from === version) throw new Error(`${id} is already ${version}`);
  const edits = versionEdits(repo, from, version, false);
  if (!edits.some((e) => e.file === "mod.json")) throw new Error(`mod.json of ${repo} does not name ${from} as expected`);
  const readmeLines = (rev: string) => (tryGit(repo, "show", `${rev}:README.md`) ?? "").split("\n");
  const plan: VersionPlan = { id, repo, from, to: version, edits };
  const readme = edits.find((e) => e.file === "README.md");
  if (readme) plan.readme = readme.lines.map((n) => readmeLines("HEAD")[n - 1]);
  if (!opts.confirm) return plan;
  if (git(repo, "status", "--porcelain", "--untracked-files=no")) throw new Error(`${repo} has uncommitted changes; commit them first`);
  const identity = stackIdentity(root);
  versionEdits(repo, from, version, true);
  git(repo, ...identity, "commit", "-q", "-m", opts.message ?? `${id}: ${version}`, "--", ...edits.map((e) => e.file));
  plan.commit = git(repo, "rev-parse", "HEAD");
  return plan;
}

// ---------- merge: feature branches into a new mod branch ----------

export interface MergeCheck { file: string; merge: string; why: "text merge conflicts" | "differs from a text merge" }
export interface MergePlan { id: string; repo: string; into: string; branches: string[]; name: string; result?: string; version?: string;
  state: "merged" | "conflict" | "made"; conflict?: { branch: string; files: string[] }; checks: MergeCheck[]; resolved: string[]; contained: string[];
  /** what resolving mod.json by its structure did: arrays joined, our scalar kept */
  structural: string[] }

const VERSION_TOKEN = /\b\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.+-]*[0-9A-Za-z])?/g;

/** Resolve conflict hunks whose sides differ only in a version: both become `version`. Null when any other hunk is left. */
function resolveVersions(text: string, version: string): string | null {
  let left = false;
  const out = text.replace(/^<{7}[^\n]*\n([\s\S]*?)(?:^\|{7}[^\n]*\n[\s\S]*?)?^={7}\n([\s\S]*?)^>{7}[^\n]*\n/gm, (hunk, ours: string, theirs: string) => {
    const a = ours.replace(VERSION_TOKEN, version), b = theirs.replace(VERSION_TOKEN, version);
    if (a === b) return a;
    left = true;
    return hunk;
  });
  return left ? null : out;
}

/** Files both parents of merge `m` changed, where a plain text merge would conflict or give other bytes than `m` holds
 *  (the merge driver, mergiraf, joined them its own way): those are the files to read. */
function mergeChecks(repo: string, m: string): MergeCheck[] {
  const [p1, p2] = git(repo, "rev-list", "--parents", "-n", "1", m).split(" ").slice(1);
  const base = git(repo, "merge-base", p1, p2);
  const changed = (a: string) => new Set(git(repo, "diff", "--name-only", "--no-renames", base, a).split("\n").filter(Boolean));
  const theirs = changed(p2);
  const tmp = mkdtempSync(join(tmpdir(), "tg-merge-"));
  const checks: MergeCheck[] = [];
  try {
    for (const file of [...changed(p1)].filter((f) => theirs.has(f))) {
      const blob = (rev: string, name: string) => { const p = join(tmp, name); writeFileSync(p, exec("git", ["-C", repo, "show", `${rev}:${file}`]).out); return p; };
      const r = exec("git", ["merge-file", "-p", blob(p1, "ours"), blob(base, "base"), blob(p2, "theirs")]);
      const merged = exec("git", ["-C", repo, "show", `${m}:${file}`]).out;
      if (r.code !== 0) checks.push({ file, merge: m, why: "text merge conflicts" });
      else if (r.out !== merged) checks.push({ file, merge: m, why: "differs from a text merge" });
    }
  } finally { rmSync(tmp, { recursive: true, force: true }); }
  return checks;
}

/** Merge feature `branches` of mod `id` onto `into` in a scratch worktree of its checkout, one merge commit each, and with
 *  `version` set that version everywhere it is asserted (a conflict only in version strings resolves to it). The owner's
 *  checkout is not touched; with confirm the result becomes branch `name` there. */
export function mergeMod(root: string, id: string, branches: string[], opts: { name: string; into?: string; version?: string; repo?: string; confirm?: boolean }): MergePlan {
  const repo = checkoutOf(root, id, opts.repo);
  const into = git(repo, "rev-parse", `${opts.into ?? "HEAD"}^{commit}`);
  if (tryGit(repo, "rev-parse", "--verify", "-q", `refs/heads/${opts.name}`)) throw new Error(`branch ${opts.name} exists in ${repo}; pick another --name`);
  const plan: MergePlan = { id, repo, into, branches, name: opts.name, state: "merged", checks: [], resolved: [], contained: [], structural: [], version: opts.version };
  const work = join(root, "out/stack/merge", id);
  const drop = () => { tryGit(repo, "worktree", "remove", "--force", work); rmSync(work, { recursive: true, force: true }); tryGit(repo, "worktree", "prune"); };
  drop();
  mkdirSync(dirname(work), { recursive: true });
  const identity = stackIdentity(root);
  try {
    git(repo, "worktree", "add", "-q", "--detach", work, into);
    for (const b of branches) {
      if (tryGit(work, "merge-base", "--is-ancestor", b, "HEAD") !== null) { plan.contained.push(b); continue; }
      const r = exec("git", ["-C", work, ...identity, "merge", "--no-ff", "--no-edit", "-m", `${id}: merge ${b.replace(/^(refs\/)?(remotes\/)?/, "")}`, b]);
      if (r.code === 0) { plan.checks.push(...mergeChecks(work, git(work, "rev-parse", "HEAD"))); continue; }
      const files = (tryGit(work, "diff", "--name-only", "--diff-filter=U") ?? "").split("\n").filter(Boolean);
      // mod.json is merged by its structure (both sides adding to one array is no conflict); a version-only conflict elsewhere takes `version`
      const notes: string[] = [];
      const fixed = files.map((f) => {
        if (f === "mod.json") {
          const stage = (n: number) => tryGit(work, "show", `:${n}:mod.json`);
          const ours = stage(2), theirs = stage(3), mb = tryGit(work, "merge-base", "HEAD", b);
          const m = ours !== null && theirs !== null ? mergeManifest(mb ? tryGit(work, "show", `${mb}:mod.json`) : null, ours, theirs, opts.version) : null;
          if (m) { notes.push(...m.notes.map((n) => `mod.json ${n}`)); return [f, m.text] as const; }
        }
        return [f, opts.version ? resolveVersions(readFileSync(join(work, f), "utf8"), opts.version) : null] as const;
      });
      if (!files.length || fixed.some(([, t]) => t === null)) {
        tryGit(work, "merge", "--abort");
        return { ...plan, state: "conflict", conflict: { branch: b, files: files.length ? files : [r.err.split("\n").at(-1) ?? "merge failed"] } };
      }
      plan.structural.push(...notes);
      for (const [f, t] of fixed) { writeFileSync(join(work, f), t!); git(work, "add", "--", f); }
      plan.resolved.push(...files);
      git(work, ...identity, "-c", "core.editor=true", "commit", "-q", "--no-edit");
      plan.checks.push(...mergeChecks(work, git(work, "rev-parse", "HEAD")));
    }
    const now = versionAt(work, "HEAD");
    if (opts.version && now && now !== opts.version) {
      const edits = versionEdits(work, now, opts.version, true);
      git(work, ...identity, "commit", "-q", "-m", `${id}: ${opts.version}`, "--", ...edits.map((e) => e.file));
    }
    plan.result = git(work, "rev-parse", "HEAD");
  } finally { drop(); }
  if (opts.confirm) { git(repo, "branch", opts.name, plan.result!); plan.state = "made"; }
  return plan;
}

// ---------- squash ----------

export interface SquashResult { branch: string; base: string; commit: string | null; tree: string; equal: boolean; how: "tree" | "merge-tree"; detail?: string; commits: number }

/** One commit on `base` holding what `branch` changes. On a branch that descends from base the tree is the branch's own;
 *  otherwise git merge-tree replays the branch's change onto base and the patch (by patch id) must be the same. */
export function squash(root: string, branch: string, base: string, opts: { name?: string; message?: string; dryRun?: boolean; force?: boolean } = {}): SquashResult {
  const tip = git(root, "rev-parse", branch), onto = git(root, "rev-parse", base);
  const mb = git(root, "merge-base", tip, onto);
  const commits = Number(git(root, "rev-list", "--count", `${mb}..${tip}`));
  let tree: string, how: SquashResult["how"];
  if (mb === onto) { tree = git(root, "rev-parse", `${tip}^{tree}`); how = "tree"; }
  else {
    // Git 2.39 in the test container can compute the base but cannot take --merge-base.
    const r = exec("git", ["-C", root, "merge-tree", "--write-tree", onto, tip]);
    if (r.code !== 0 && r.code !== 1) throw new Error(`git merge-tree failed: ${r.err.trim()}`);
    if (r.code === 1) return { branch, base, commit: null, tree: "", equal: false, how: "merge-tree", commits, detail: `conflict replaying ${branch} onto ${base}:\n${r.out.split("\n").slice(1, 8).join("\n")}` };
    tree = r.out.split("\n")[0]; how = "merge-tree";
  }
  const subjects = git(root, "log", "--reverse", "--format=%s", `${mb}..${tip}`).split("\n").filter(Boolean);
  const message = opts.message ?? (subjects.length === 1 ? git(root, "log", "-1", "--format=%B", tip) : null);
  if (!message) throw new Error(`${commits} commits: give the squash its message with --message="area: what"\n${subjects.map((s) => `  ${s}`).join("\n")}`);
  const pid = (a: string, b: string) => exec("git", ["patch-id", "--stable"], { input: execFileSync("git", ["-C", root, "diff", a, b], { encoding: "utf8", maxBuffer: 1 << 28 }) }).out.split(" ")[0];
  if (opts.dryRun) return { branch, base, commit: null, tree, equal: how === "tree" || pid(mb, tip) === pid(onto, tree), how, commits };
  const env = { ...process.env, GIT_AUTHOR_DATE: git(root, "log", "-1", "--format=%aI", tip) };
  const commit = execFileSync("git", ["-C", root, "commit-tree", tree, "-p", onto, "-F", "-"], { input: message, encoding: "utf8", env }).trim();
  const equal = how === "tree" ? git(root, "rev-parse", `${commit}^{tree}`) === git(root, "rev-parse", `${tip}^{tree}`) : pid(mb, tip) === pid(onto, commit);
  const name = opts.name ?? `${branch.replace(/^refs\/heads\//, "")}-squash`;
  if (!equal) return { branch, base, commit, tree, equal, how, commits, detail: "the squash does not hold the same change; no branch made" };
  if (tryGit(root, "rev-parse", "--verify", "-q", `refs/heads/${name}`) && !opts.force) throw new Error(`branch ${name} exists; --name=<other> or --force`);
  git(root, "branch", "-f", name, commit);
  return { branch: name, base, commit, tree, equal, how, commits };
}

// ---------- release: tag and GitHub release on the fork, Actions off around the tag push ----------

export interface ReleasePlan { id: string; repo: string; tag: string; commit: string; zip: string; zipSha: string; steps: string[]; state: "ready" | "current" | "refused"; detail?: string; result?: string[] }

/** The fork's release of mod `id` at `commit` with `zip` as its asset. Refuses a tag that exists at another commit
 *  (the version was not bumped). With confirm: disable the CI workflow and Actions, push the tag, create the release,
 *  download the asset back and compare, put Actions back as they were and cancel any run the tag queued. */
export function releaseMod(root: string, id: string, opts: { commit?: string; zip: string; repo?: string; notes?: string; confirm?: boolean; exec?: Exec; workflow?: string;
  /** {name} {version} {id} {tag}; default "{name} {version}" */
  title?: string; latest?: boolean }): ReleasePlan {
  const x = opts.exec ?? exec, stack = need(root), cfg = readPublish(root);
  const pinned = stack.mods[id];
  const url = pinned && stack.fork && ownerOf(pinned.url) === ownerOf(stack.fork) ? pinned.url : forkUrl(stack, modUrl(root, id));
  if (!url) throw new Error(`${STACK_FILE} names no fork`);
  assertOwn(stack, url);
  const repoPath = opts.repo ? resolve(opts.repo) : cfg.tracks?.[id]?.repo ? repoDir(root, cfg.tracks[id].repo!) : null;
  if (!repoPath) throw new Error(`no checkout of ${id}: --repo=<checkout> or tracks.${id}.repo in ${PUBLISH_FILE}`);
  const commit = git(repoPath, "rev-parse", opts.commit ?? pinned?.rev ?? "HEAD");
  const version = versionAt(repoPath, commit);
  if (!version) throw new Error(`${short(commit)} has no mod.json`);
  const tag = `v${version}`, repo = slug(url);
  const name = (JSON.parse(tryGit(repoPath, "show", `${commit}:mod.json`) ?? "{}") as { name?: string }).name ?? id;
  const title = (opts.title ?? "{name} {version}").replace(/\{(name|version|id|tag)\}/g, (_m, k: string) => ({ name, version, id, tag })[k]!);
  const latest = opts.latest !== false;
  if (!existsSync(opts.zip)) throw new Error(`${opts.zip} does not exist (tg dev stack site build, or tg dev stack pack)`);
  const zipSha = sha256(readFileSync(opts.zip));
  // the zip must be this version of this mod
  const rel = exec("unzip", ["-p", opts.zip, "release.json"]);
  if (rel.code === 0) {
    const m = (JSON.parse(rel.out) as { manifest?: { id: string; version: string } }).manifest;
    if (m && (m.id !== id || m.version !== version)) throw new Error(`${opts.zip} holds ${m.id} ${m.version}, not ${id} ${version}`);
  }
  const refs = lsRemote(url);
  const there = refs.get(`refs/tags/${tag}^{}`) ?? refs.get(`refs/tags/${tag}`);
  const wf = opts.workflow ?? ".github/workflows/ci.yml";
  const steps = [
    `gh api -X PUT repos/${repo}/actions/workflows/<${wf}>/disable; gh api -X PUT repos/${repo}/actions/permissions -F enabled=false`,
    `git push ${url} ${short(commit)}:refs/tags/${tag} (annotated)`,
    `gh release create ${tag} tinkerglass-mod.zip (sha256 ${zipSha.slice(0, 16)}) -R ${repo} --verify-tag --title "${title}" --latest=${latest}`,
    `gh release download ${tag} -R ${repo}, compare bytes`,
    `Actions and the workflow back as they were; cancel runs on ${tag}`,
  ];
  const plan: ReleasePlan = { id, repo, tag, commit, zip: opts.zip, zipSha, steps, state: "ready" };
  if (there && there !== commit) return { ...plan, state: "refused", detail: `${tag} exists at ${short(there)}, not ${short(commit)}: bump the version in mod.json` };
  if (there) {
    const asset = releaseAsset(repo, tag, "tinkerglass-mod.zip", x);
    return asset === zipSha ? { ...plan, state: "current", detail: `${tag} is released with this asset` }
      : { ...plan, state: "refused", detail: `${tag} exists at this commit but its asset is ${asset ? asset.slice(0, 16) : "missing"}, not ${zipSha.slice(0, 16)}` };
  }
  if (!opts.confirm) return plan;
  const user = basename(ownerOf(url));
  const token = x(GH(), ["auth", "token", "-u", user]);
  if (token.code) throw new Error(`gh has no login for ${user}`);
  const env = { GH_TOKEN: token.out };
  const gh = (...a: string[]) => { const r = x(GH(), a, { env }); if (r.code) throw new Error(`gh ${a.join(" ")}: ${r.err}`); return r.out; };
  const result: string[] = [];
  const perm = JSON.parse(gh("api", `repos/${repo}/actions/permissions`)) as { enabled: boolean; allowed_actions?: string };
  const wfId = x(GH(), ["api", `repos/${repo}/actions/workflows`, "--jq", `.workflows[] | select(.path=="${wf}" and .state=="active") | .id`], { env }).out;
  const tmp = mkdtempSync(join(tmpdir(), "tg-release-"));
  try {
    if (wfId) { gh("api", "-X", "PUT", `repos/${repo}/actions/workflows/${wfId}/disable`); result.push(`workflow ${wf} disabled`); }
    if (perm.enabled) { gh("api", "-X", "PUT", `repos/${repo}/actions/permissions`, "-F", "enabled=false"); result.push("Actions off"); }
    const localTag = tryGit(repoPath, "rev-parse", "--verify", "-q", `refs/tags/${tag}^{commit}`);
    if (localTag && localTag !== commit) throw new Error(`the checkout's own tag ${tag} is at ${short(localTag)}, not ${short(commit)}`);
    if (!localTag) git(repoPath, "tag", "-a", tag, "-m", `${id} ${version}`, commit);
    const push = x("git", ["-C", repoPath, "-c", "credential.helper=", "-c", `credential.helper=!${GH()} auth git-credential`, "push", "-q", url, `refs/tags/${tag}`], { env: { ...env, GIT_TERMINAL_PROMPT: "0" } });
    if (push.code) throw new Error(`tag push refused: ${push.err}`);
    result.push(`pushed ${tag}`);
    const asset = join(tmp, "tinkerglass-mod.zip");
    copyFileSync(opts.zip, asset);
    const notes = join(tmp, "notes.md");
    writeFileSync(notes, opts.notes ?? `${id} ${version}`);
    gh("release", "create", tag, asset, "-R", repo, "--verify-tag", "--title", title, `--latest=${latest}`, "--notes-file", notes);
    result.push(`release ${tag} created`);
    const back = join(tmp, "back");
    mkdirSync(back);
    gh("release", "download", tag, "-R", repo, "-p", "tinkerglass-mod.zip", "-D", back);
    const same = sha256(readFileSync(join(back, "tinkerglass-mod.zip"))) === zipSha;
    result.push(same ? "asset downloaded back: identical" : "ASSET DIFFERS after download");
    if (!same) plan.state = "refused";
  } finally {
    if (perm.enabled) {
      x(GH(), ["api", "-X", "PUT", `repos/${repo}/actions/permissions`, "-F", "enabled=true", "-f", `allowed_actions=${perm.allowed_actions ?? "all"}`], { env });
      const runs = x(GH(), ["api", `repos/${repo}/actions/runs?per_page=20`, "--jq", `.workflow_runs[] | select(.status!="completed" and .head_branch=="${tag}") | .id`], { env }).out.split("\n").filter(Boolean);
      for (const r of runs) x(GH(), ["api", "-X", "POST", `repos/${repo}/actions/runs/${r}/cancel`], { env });
      result.push(`Actions on${runs.length ? `, ${runs.length} run(s) on the tag cancelled` : ""}`);
    }
    if (wfId) { x(GH(), ["api", "-X", "PUT", `repos/${repo}/actions/workflows/${wfId}/enable`], { env }); result.push(`workflow ${wf} enabled`); }
    rmSync(tmp, { recursive: true, force: true });
  }
  return { ...plan, result };
}

// ---------- site: build, stage with the privacy scan, publish, verify ----------

export interface SiteStep { step: string; ran: boolean; ok: boolean; detail: string }

const TOOLS = (root: string) => join(root, "tools/site");

/** The whole site release: build and stage (local, always), then upload, publish and verify (with confirm). */
export function publishSite(root: string, opts: { confirm?: boolean; steps?: string[]; exec?: Exec; log?: (s: string) => void; work?: string } = {}): SiteStep[] {
  const x = opts.exec ?? exec, cfg = readPublish(root), log = opts.log ?? (() => {});
  const site = cfg.site;
  if (!site?.url) throw new Error(`no site in ${PUBLISH_FILE}: {"site": {"url", "ssh", "stage", "www", "backup", "nginx", "addresses", "work"}}`);
  const rev = git(root, "rev-parse", "--short=8", "HEAD");
  // --work keeps a variant's build and stage apart from the publishing worktree's
  const work = resolve((opts.work ?? site.work ?? join(root, "out/site")).replace(/^~/, process.env.HOME ?? "~"));
  const conf = join(work, `config-${rev}.json`);
  mkdirSync(work, { recursive: true });
  writeFileSync(conf, JSON.stringify({ ...site, root, rev, work, tracks: Object.fromEntries(Object.entries(cfg.tracks ?? {}).map(([k, v]) => [k, v.repo ? repoDir(root, v.repo) : null])),
    sources: Object.fromEntries(Object.entries(site.sources ?? {}).map(([k, v]) => [k, repoDir(root, v)])) }, null, 2));
  const want = opts.steps ?? ["build", "stage", "upload", "publish", "verify"];
  const remoteSteps = new Set(["upload", "publish", "verify"]);
  const out: SiteStep[] = [];
  // the site links our commits: those on top of upstream as last fetched that no remote has yet (what is on the fork is
  // public already, and a line it added and a later commit removed cannot be taken back here)
  if (want.includes("stage") || want.includes("publish")) {
    const upstream = tryGit(root, "rev-parse", "--verify", "-q", "refs/stack/upstream");
    const hits = upstream ? scanCommits(root, ["HEAD", "--not", upstream, "--remotes"], privacyPatterns(root)) : [];
    out.push({ step: "commits", ran: !!upstream, ok: !hits.length, detail: !upstream ? "upstream not fetched yet (tg dev stack platform): commit messages not scanned"
      : hits.length ? `the privacy scan found these in commits on upstream:\n${hitsText(hits)}` : "privacy scan of our commits: clean" });
    if (hits.length) return out;
  }
  const cmds: Record<string, [string, string[]]> = {
    build: ["python3", [join(TOOLS(root), "build.py"), conf]],
    stage: ["python3", [join(TOOLS(root), "stage.py"), conf]],
    upload: ["python3", [join(TOOLS(root), "stage.py"), conf, "--upload"]],
    publish: ["python3", [join(TOOLS(root), "publish.py"), conf]],
    verify: ["python3", [join(TOOLS(root), "verify.py"), conf]],
  };
  for (const step of want) {
    const [cmd, args] = cmds[step] ?? (() => { throw new Error(`unknown site step ${step}`); })();
    if (remoteSteps.has(step) && !opts.confirm) { out.push({ step, ran: false, ok: true, detail: `would run: ${cmd} ${args.map((a) => relative(root, a) || a).join(" ")}` }); continue; }
    log(`site ${step}`);
    const r = x(cmd, args, { cwd: root });
    out.push({ step, ran: true, ok: r.code === 0, detail: `${r.out}\n${r.err}`.trim().split("\n").slice(-12).join("\n") });
    if (r.code) break;
  }
  return out;
}
