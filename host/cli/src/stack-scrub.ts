// tg dev stack scrub: replace the words the push scan forbids (device ids, host names) in the commits a push would
// publish, with the replacements stack.publish.json's `scrub` names. The rewrite is a function of each blob, applied to
// every file a commit changed against the base, so a later commit never conflicts and the tip's tree stays the same
// unless the tip itself holds a match.
import { spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { exec, forkRemote, readPublish } from "./stack-publish.ts";
import { hitsText, privacyPatterns, recordPlatform, scanCommits, type PrivacyHit } from "./stack-src.ts";
import { git, readStack } from "./stock.ts";

export interface ScrubChange { commit: string; where: string; from: string; to: string }
export interface ScrubPlan {
  base: string;
  commits: number;
  changes: ScrubChange[];
  /** matches the scrub map has no word for: a push would still refuse them */
  unmapped: PrivacyHit[];
  /** after --confirm: the rewritten tip the branch moved to, and where the old one is kept */
  result?: { tip: string; before: string; backup?: string; tipTreeChanged: boolean };
}

const tryGit = (cwd: string, ...args: string[]) => { try { return git(cwd, ...args); } catch { return null; } };
const escapeRe = (s: string) => s.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
const raw = (root: string, args: string[], input?: Buffer): Buffer => {
  const r = spawnSync("git", ["-C", root, ...args], { input, maxBuffer: 1 << 30, stdio: [input ? "pipe" : "ignore", "pipe", "pipe"] });
  if (r.status !== 0) throw new Error(`git ${args.join(" ")}: ${r.stderr.toString().trim()}`);
  return r.stdout;
};

/** Each word of the map, as a whole word in any case, to its replacement in the match's case (p0d1, P0D1 to q2e3, Q2E3). */
export function replacer(map: Record<string, string>): { fix: (text: string) => string; pairs: (text: string) => [string, string][] } | null {
  const words = Object.keys(map).filter(Boolean).sort((a, b) => b.length - a.length);
  if (!words.length) return null;
  const to = new Map(Object.entries(map).map(([k, v]) => [k.toLowerCase(), v]));
  const re = new RegExp(`(?<![A-Za-z0-9_])(?:${words.map(escapeRe).join("|")})(?![A-Za-z0-9_])`, "gi");
  const one = (m: string) => {
    const v = to.get(m.toLowerCase())!;
    return m === m.toLowerCase() ? v.toLowerCase() : m === m.toUpperCase() ? v.toUpperCase() : v.charAt(0).toUpperCase() + v.slice(1).toLowerCase();
  };
  return { fix: (text) => text.replace(re, one), pairs: (text) => [...text.matchAll(re)].map((m) => [m[0], one(m[0])]) };
}

/** The fork's tip of this branch (merge-base, so a rebased branch is all new), else upstream's main. */
function defaultBase(root: string): string {
  const stack = readStack(root), remote = stack ? forkRemote(root, stack, readPublish(root)) : null;
  const branch = git(root, "rev-parse", "--abbrev-ref", "HEAD");
  for (const ref of [remote && branch !== "HEAD" ? `refs/remotes/${remote}/${branch}` : "", "refs/stack/upstream", "refs/remotes/upstream/main", "refs/remotes/origin/main"]) {
    const tip = ref && tryGit(root, "rev-parse", "--verify", "-q", ref);
    if (tip) return git(root, "merge-base", "HEAD", tip);
  }
  throw new Error("no base to scrub from: pass --base=<commit> (neither the fork's tip nor upstream's main is fetched)");
}

export function scrub(root: string, opts: { base?: string; confirm?: boolean } = {}): ScrubPlan {
  const cfg = readPublish(root), bad = privacyPatterns(root), words = replacer(cfg.scrub ?? {}), fix = words?.fix;
  const dirty = tryGit(root, "status", "--porcelain", "--untracked-files=no");
  if (dirty) throw new Error(`the tree has uncommitted changes; commit them first:\n${dirty}`);
  const head = git(root, "rev-parse", "HEAD"), base = git(root, "rev-parse", `${opts.base ?? defaultBase(root)}^{commit}`);
  if (tryGit(root, "merge-base", "--is-ancestor", base, head) === null) throw new Error(`${base.slice(0, 8)} is not an ancestor of HEAD`);
  const range = git(root, "rev-list", "--reverse", "--topo-order", `${base}..${head}`).split("\n").filter(Boolean);
  const plan: ScrubPlan = { base, commits: range.length, changes: [], unmapped: [] };
  for (const h of scanCommits(root, [`${base}..${head}`], bad)) {
    const pairs = h.line !== undefined && words ? words.pairs(h.line) : [];
    for (const [from, to] of pairs) plan.changes.push({ commit: h.commit, where: h.where, from, to });
    // what the line still holds after the replacement is a match the map has no word for
    const left = h.line !== undefined && fix ? bad.exec(fix(h.line)) : bad.exec(h.line ?? h.match);
    if (left) plan.unmapped.push({ ...h, match: left[0] });
  }
  if (!opts.confirm || !fix || !plan.changes.length) return plan;

  const blobs = new Map<string, string>();   // a blob and what it becomes (itself when nothing matches)
  const scrubbed = (oid: string): string => {
    let to = blobs.get(oid);
    if (to) return to;
    const data = raw(root, ["cat-file", "blob", oid]);
    to = oid;
    if (!data.subarray(0, 8000).includes(0)) {
      const text = data.toString("latin1"), out = fix(text);
      if (out !== text) to = raw(root, ["hash-object", "-w", "--stdin"], Buffer.from(out, "latin1")).toString().trim();
    }
    blobs.set(oid, to);
    return to;
  };
  const tmp = mkdtempSync(join(tmpdir(), "tg-scrub-")), index = join(tmp, "index");
  const rewritten = new Map<string, string>();
  let tipFiles: string[] = [];
  try {
    for (const c of range) {
      const info = git(root, "cat-file", "commit", c), cut = info.indexOf("\n\n");
      const headers = info.slice(0, cut), message = info.slice(cut + 2);
      const parents = [...headers.matchAll(/^parent ([0-9a-f]{40})$/gm)].map((m) => m[1]), newParents = parents.map((p) => rewritten.get(p) ?? p);
      // the files this commit differs from the base in are the ones that can hold what the range added
      const diff = raw(root, ["diff-tree", "-r", "--raw", "--no-renames", "-z", "--no-abbrev", base, c]).toString("latin1").split("\0");
      const updates: string[] = [], files: string[] = [];
      for (let i = 0; i + 1 < diff.length; i += 2) {
        const m = /^:\d+ (\d+) [0-9a-f]+ ([0-9a-f]+) (\w)$/.exec(diff[i]);
        if (!m || m[3] === "D" || m[1] === "160000") continue;
        const to = scrubbed(m[2]);
        if (to !== m[2]) { updates.push(`${m[1]} ${to}\t${Buffer.from(diff[i + 1], "latin1").toString()}`); files.push(Buffer.from(diff[i + 1], "latin1").toString()); }
      }
      const env = { ...process.env, GIT_INDEX_FILE: index };
      const idx = (args: string[], input?: string) => {
        const r = spawnSync("git", ["-C", root, ...args], { env, input, encoding: "utf8" });
        if (r.status !== 0) throw new Error(`git ${args.join(" ")}: ${r.stderr.trim()}`);
        return r.stdout.trim();
      };
      rmSync(index, { force: true });
      idx(["read-tree", c]);
      if (updates.length) idx(["update-index", "--index-info"], updates.join("\n") + "\n");
      const tree = idx(["write-tree"]), text = fix(message);
      if (c === head) tipFiles = files;
      if (tree === git(root, "rev-parse", `${c}^{tree}`) && text === message && newParents.every((p, i) => p === parents[i])) { rewritten.set(c, c); continue; }
      const a = /^author (.*) <(.*)> (\d+ [+-]\d{4})$/m.exec(headers)!, k = /^committer (.*) <(.*)> (\d+ [+-]\d{4})$/m.exec(headers)!;
      const made = exec("git", ["-C", root, "commit-tree", tree, ...newParents.flatMap((p) => ["-p", p]), "-F", "-"], { input: text.replace(/\n*$/, "\n"), env: {
        GIT_AUTHOR_NAME: a[1], GIT_AUTHOR_EMAIL: a[2], GIT_AUTHOR_DATE: a[3], GIT_COMMITTER_NAME: k[1], GIT_COMMITTER_EMAIL: k[2], GIT_COMMITTER_DATE: k[3] } });
      if (made.code) throw new Error(`git commit-tree: ${made.err}`);
      rewritten.set(c, made.out);
    }
  } finally { rmSync(tmp, { recursive: true, force: true }); }
  const tip = rewritten.get(head) ?? head;
  const treeChanged = git(root, "rev-parse", `${tip}^{tree}`) !== git(root, "rev-parse", `${head}^{tree}`);
  if (treeChanged !== tipFiles.length > 0) throw new Error(`the rewritten tip's tree differs from the old tip's where no match was replaced: nothing moved (${tip})`);
  const branch = git(root, "rev-parse", "--abbrev-ref", "HEAD");
  git(root, "reset", "-q", "--hard", tip);
  const entry = branch === "HEAD" ? null : recordPlatform(root, branch, head, tip);
  plan.unmapped = scanCommits(root, [`${base}..${tip}`], bad);
  plan.result = { tip, before: head, backup: entry?.backup, tipTreeChanged: treeChanged };
  return plan;
}

export function scrubText(plan: ScrubPlan, confirm: boolean): string {
  const count = new Map<string, number>();
  for (const c of plan.changes) { const k = `${c.commit.slice(0, 8)} ${c.where}: ${c.from} -> ${c.to}`; count.set(k, (count.get(k) ?? 0) + 1); }
  const rows = [...count].map(([k, n]) => `  ${k}${n > 1 ? ` (x${n})` : ""}`);
  return [`${plan.commits} commit(s) since ${plan.base.slice(0, 8)}; ${plan.changes.length} match(es) with a replacement`,
    ...rows.slice(0, 40), ...(rows.length > 40 ? [`  ... ${rows.length - 40} more`] : []),
    ...(plan.unmapped.length ? [`${plan.unmapped.length} match(es) with no replacement in stack.publish.json "scrub" (a push refuses them):`, hitsText(plan.unmapped)] : []),
    plan.result ? `rewritten: the branch is at ${plan.result.tip.slice(0, 8)} (was ${plan.result.before.slice(0, 8)}${plan.result.backup ? `, kept as ${plan.result.backup}` : ""}); tip tree ${plan.result.tipTreeChanged ? "CHANGED (the tip itself held a match)" : "unchanged"}`
      : !plan.changes.length ? "nothing to replace" : confirm ? "" : "plan only: --confirm rewrites those commits"].filter(Boolean).join("\n");
}
