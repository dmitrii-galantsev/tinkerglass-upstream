// Where a mod can come from and how each source stands against upstream: releases, sibling
// checkouts, branches of the owner's fork, open pull requests. Comparisons run in a bare cache
// repository per mod (out/stack/repos), so a checkout of the owner's is only ever read; a bump
// rebases in a throwaway worktree of that cache and moves a branch only after the result built.
// Pushes go to the owner of stack.json's `fork` and nowhere else.
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync, readFileSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { basename, dirname, join } from "node:path";
import { git, modId, pins, readLocal, readStack, STACK_FILE, writeLocal, type Stack } from "./stock.ts";

const GH = () => process.env.TG_GH ?? "gh";
const DECIDE = () => process.env.TG_DECIDE ?? "decide";
const SHA = /^[0-9a-f]{40}$/;
const MAX_COMMITS = 60;

const need = (root: string): Stack => {
  const stack = readStack(root);
  if (!stack) throw new Error(`no ${STACK_FILE} in ${root}`);
  return stack;
};
const tryGit = (cwd: string, ...args: string[]) => { try { return git(cwd, ...args); } catch { return null; } };
const bare = (url: string) => url.replace(/\/$/, "").replace(/\.git$/, "");
/** "https://github.com/owner" of ".../owner/repo": who a repository belongs to */
export const ownerOf = (url: string) => dirname(bare(url));
const repoName = (url: string) => basename(bare(url));
const slug = (url: string) => /github\.com[/:]([^/]+\/[^/]+)$/.exec(bare(url))?.[1] ?? url;

export function modUrl(root: string, id: string): string {
  const stack = need(root);
  return stack.mods[id]?.url ?? `${ownerOf(stack.upstream.url)}/tinkerglass-mod-${id.replaceAll("_", "-")}`;
}
/** The owner's fork of a repository, by the name upstream gives it. */
export const forkUrl = (stack: Stack, url: string) => stack.fork ? `${ownerOf(stack.fork)}/${repoName(url)}` : null;

/** Nothing is pushed anywhere but to the owner of stack.json's fork. */
export function assertOwn(stack: Stack, url: string): void {
  if (!stack.fork) throw new Error(`${STACK_FILE} names no "fork": nothing can be pushed`);
  if (ownerOf(url) !== ownerOf(stack.fork) || ownerOf(url) === ownerOf(stack.upstream.url))
    throw new Error(`${url} is not a repository of ${ownerOf(stack.fork)}: not pushed`);
}

/** Keys and tokens anywhere (as tools/site/stage.py), plus stack.publish.json's site.privacy: host names, device ids. */
export function privacyPatterns(root: string): RegExp {
  const f = join(root, "stack.publish.json");
  const own = existsSync(f) ? (JSON.parse(readFileSync(f, "utf8")) as { site?: { privacy?: string[] } }).site?.privacy ?? [] : [];
  return new RegExp([String.raw`-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----`, String.raw`gh[pousr]_[a-zA-Z0-9]{32,}`, String.raw`github_pat_[a-zA-Z0-9_]{50,}`,
    String.raw`AKIA[A-Z0-9]{16}`, String.raw`xox[baprs]-[a-zA-Z0-9-]{24,}`, ...own].join("|"), "i");
}

export interface PrivacyHit { commit: string; where: "message" | string; match: string; /** the line that holds it */ line?: string }

/** What a push or publish makes public besides files: the messages and added lines of the commits `range` selects
 *  (git rev-list arguments). The site's scan reads the files it serves; commit messages are only read here. */
export function scanCommits(repo: string, range: string[], bad: RegExp): PrivacyHit[] {
  const log = execFileSync("git", ["-C", repo, "log", "--no-color", "--format=%x00%H%n%an <%ae>%n%B%x00", "-p", "--no-ext-diff", ...range],
    { encoding: "utf8", maxBuffer: 1 << 30, stdio: ["ignore", "pipe", "pipe"] });
  const hits: PrivacyHit[] = [];
  for (const [, commit, message, diff] of log.matchAll(/\x00([0-9a-f]{40})\n([\s\S]*?)\x00([\s\S]*?)(?=\x00[0-9a-f]{40}\n|$)/g)) {
    for (const l of message.split("\n")) { const m = bad.exec(l); if (m) hits.push({ commit, where: "message", match: m[0], line: l }); }
    let file = "";
    for (const line of diff.split("\n")) {
      if (line.startsWith("+++ ")) { file = line.replace(/^\+\+\+ (b\/)?/, ""); continue; }
      if (!line.startsWith("+")) continue;
      const x = bad.exec(line);
      if (x) hits.push({ commit, where: file, match: x[0], line: line.slice(1) });
    }
  }
  return hits;
}

export const hitsText = (hits: PrivacyHit[]) => hits.slice(0, 20).map((h) => `  ${h.commit.slice(0, 8)} ${h.where}: ${h.match}`).join("\n");

function lsRemote(url: string): Map<string, string> | null {
  const out = tryGit(".", "ls-remote", url);
  return out === null ? null : new Map(out.split("\n").filter(Boolean).map((l) => l.split("\t").reverse() as [string, string]));
}

/** The bare repository that holds every commit a comparison of this mod needs. */
function cache(root: string, id: string): string {
  const repo = join(root, "out/stack/repos", `${id}.git`);
  if (!existsSync(repo)) {
    mkdirSync(repo, { recursive: true });
    git(repo, "-c", "init.defaultBranch=main", "init", "-q", "--bare");
  }
  return repo;
}
const repoOf = (root: string, key: string) => key === "platform" ? root : cache(root, key);

export interface Counts { ahead: number; behind: number }
function counts(repo: string, ours: string, theirs: string): Counts | null {
  const out = tryGit(repo, "rev-list", "--left-right", "--count", `${theirs}...${ours}`);
  if (!out) return null;
  const [behind, ahead] = out.split(/\s+/).map(Number);
  return { ahead, behind };
}

/** Checkouts of this mod next to the worktree, each only read. */
export function siblings(root: string, id: string) {
  const parent = dirname(root);
  return readdirSync(parent, { withFileTypes: true }).filter((e) => e.isDirectory()).map((e) => join(parent, e.name))
    .filter((dir) => dir !== root && modId(dir) === id && existsSync(join(dir, ".git"))).map((dir) => {
      const branch = tryGit(dir, "rev-parse", "--abbrev-ref", "HEAD") ?? "HEAD";
      return { path: dir, name: basename(dir), branch: branch === "HEAD" ? null : branch, rev: git(dir, "rev-parse", "HEAD"),
        dirty: !!git(dir, "--no-optional-locks", "status", "--porcelain"),
        version: (JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { version?: string }).version ?? "" };
    });
}

function openPrs(url: string): { prs: Pr[] } | { error: string } {
  try {
    const out = execFileSync(GH(), ["pr", "list", "-R", slug(url), "--state", "open", "--limit", "40", "--json",
      "number,title,body,author,headRefName,headRefOid,headRepositoryOwner,isDraft,updatedAt,statusCheckRollup,url"], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
    return { prs: (JSON.parse(out) as GhPr[]).map((p) => {
      const checks = (p.statusCheckRollup ?? []).map((c) => c.conclusion || c.state || c.status || "");
      const ci = !checks.length ? "none" : checks.some((c) => /FAIL|ERROR|CANCEL|TIMED_OUT/.test(c)) ? "failing"
        : checks.some((c) => /PENDING|IN_PROGRESS|QUEUED|EXPECTED/.test(c)) ? "running" : "passing";
      return { number: p.number, title: p.title, body: (p.body ?? "").slice(0, 3000), author: p.author?.login ?? "", owner: p.headRepositoryOwner?.login ?? "",
        head: p.headRefName, rev: p.headRefOid, draft: !!p.isDraft, updated: p.updatedAt, ci, url: p.url };
    }) };
  } catch (e) {
    const err = e as { stderr?: string; message: string };
    return { error: (err.stderr || err.message).trim().split("\n")[0] };
  }
}
interface GhPr { number: number; title: string; body?: string; author?: { login: string }; headRefName: string; headRefOid: string; headRepositoryOwner?: { login: string };
  isDraft?: boolean; updatedAt: string; url: string; statusCheckRollup?: { conclusion?: string; state?: string; status?: string }[] }
export interface Pr { number: number; title: string; body: string; author: string; owner: string; head: string; rev: string; draft: boolean; updated: string; ci: string; url: string }

/** Everything mod `id` could be built from, with each source's distance from upstream's main. Fetches. */
export function sources(root: string, id: string) {
  const stack = need(root), url = modUrl(root, id), repo = cache(root, id);
  const remote = lsRemote(url);
  const main = remote?.get("refs/heads/main") ?? null;
  if (main) git(repo, "fetch", "-q", "--no-tags", url, "+refs/heads/main:refs/up/main");
  const versus = (rev: string) => main ? counts(repo, rev, main) : null;
  const tags = [...(remote?.keys() ?? [])].map((r) => /^refs\/tags\/(v(\d+)\.(\d+)\.(\d+))$/.exec(r)).filter((m) => !!m)
    .sort((a, b) => Number(b[2]) - Number(a[2]) || Number(b[3]) - Number(a[3]) || Number(b[4]) - Number(a[4]))
    .map((m) => ({ ref: m[1], rev: remote!.get(`refs/tags/${m[1]}^{}`) ?? remote!.get(`refs/tags/${m[1]}`)! }));

  const locals = siblings(root, id).map((l) => {
    git(repo, "fetch", "-q", "--no-tags", l.path, `+HEAD:refs/local/${l.name}`);
    return { ...l, ...versus(l.rev) };
  });

  const fork = forkUrl(stack, url), forkRefs = fork ? lsRemote(fork) : null;
  const heads = [...(forkRefs ?? [])].filter(([ref]) => ref.startsWith("refs/heads/")).map(([ref, rev]) => ({ name: ref.slice(11), rev }));
  if (fork && heads.length) git(repo, "fetch", "-q", "--no-tags", "--prune", fork, "+refs/heads/*:refs/fork/*");
  // a fork carries copies of upstream's branches: only the others are the owner's
  const branches = heads.filter((b) => !remote?.has(`refs/heads/${b.name}`)).map((b) => ({ ...b, ...versus(b.rev),
    checkout: locals.find((l) => l.branch === b.name)?.name ?? null }));

  const listed = remote ? openPrs(url) : { error: `${url} cannot be read` };
  const prs = "prs" in listed ? listed.prs : [];
  const prHeads = prs.filter((p) => remote?.has(`refs/pull/${p.number}/head`)).map((p) => `+refs/pull/${p.number}/head:refs/pr/${p.number}`);
  if (prHeads.length && main) tryGit(repo, "fetch", "-q", "--no-tags", url, ...prHeads);
  return { id, url, main, tags, locals, fork: fork && forkRefs ? fork : null, branches,
    prs: prs.map((p) => ({ ...p, ...(tryGit(repo, "cat-file", "-e", p.rev) !== null ? versus(p.rev) : {}) })),
    ...("error" in listed ? { prsError: listed.error } : {}), merge: readLocal(root).merge.includes(id) };
}

/** The platform: every branch that has a worktree against upstream's main, our branch on the fork, upstream's open pull requests. Fetches. */
export function platform(root: string) {
  const stack = need(root);
  git(root, "fetch", "-q", "--no-tags", stack.upstream.url, `+refs/heads/${stack.upstream.branch}:refs/stack/upstream`);
  const up = git(root, "rev-parse", "refs/stack/upstream");
  const here = realpathSync(root);
  const branches = git(root, "worktree", "list", "--porcelain").split("\n\n").map((block) => Object.fromEntries(block.split("\n").map((l) => {
    const i = l.indexOf(" ");
    return i < 0 ? [l, ""] : [l.slice(0, i), l.slice(i + 1)];
  })) as Record<string, string>).filter((w) => w.worktree && w.branch && existsSync(w.worktree)).map((w) => ({
    branch: w.branch.replace("refs/heads/", ""), worktree: w.worktree, current: realpathSync(w.worktree) === here, rev: w.HEAD,
    dirty: !!tryGit(w.worktree, "--no-optional-locks", "status", "--porcelain", "--untracked-files=no"), ...counts(root, w.HEAD, up),
  })).sort((a, b) => Number(b.current) - Number(a.current));
  const mine = branches.find((b) => b.current);
  const onFork = stack.fork && mine ? lsRemote(stack.fork)?.get(`refs/heads/${mine.branch}`) ?? null : null;
  const listed = openPrs(stack.upstream.url);
  return { upstream: up, branches, fork: stack.fork ?? null, onFork,
    prs: "prs" in listed ? listed.prs.map(({ body: _, ...p }) => p) : [], ...("error" in listed ? { prsError: listed.error } : {}) };
}

const area = (subject: string) => /^([a-z0-9_.-]+)(\([^)]*\))?:/i.exec(subject)?.[1].toLowerCase() ?? "other";

/** How `ours` differs from `theirs`, from git alone: the commits on each side with their messages, what ours changes by directory, the files both sides changed. */
export function diff(root: string, key: string, ours: string, theirs: string) {
  if (!SHA.test(ours) || !SHA.test(theirs)) throw new Error("diff needs two full commit ids");
  const repo = repoOf(root, key);
  const base = git(repo, "merge-base", ours, theirs);
  const log = (range: string, body: boolean) => git(repo, "log", `--max-count=${MAX_COMMITS}`, `--format=%H%x1f%s%x1f%an%x1f%as%x1f${body ? "%b" : ""}%x1e`, range)
    .split("\x1e").map((r) => r.replace(/^\n/, "")).filter(Boolean).map((r) => {
      const [sha, subject, author, date, text] = r.split("\x1f");
      return { sha, subject, author, date, body: (text ?? "").trim().slice(0, 2000), area: area(subject) };
    });
  const numstat = (range: string[]) => git(repo, "diff", "--numstat", ...range).split("\n").filter(Boolean).map((l) => {
    const [add, del, path] = l.split("\t");
    return { path, add: Number(add) || 0, del: Number(del) || 0 };
  });
  const mineFiles = numstat([base, ours]), theirFiles = new Set(numstat([base, theirs]).map((f) => f.path));
  const dirs = new Map<string, { files: number; add: number; del: number }>();
  for (const f of mineFiles) {
    const dir = f.path.split("/").slice(0, 2).join("/"), d = dirs.get(dir) ?? { files: 0, add: 0, del: 0 };
    dirs.set(dir, { files: d.files + 1, add: d.add + f.add, del: d.del + f.del });
  }
  const mine = log(`${theirs}..${ours}`, true);
  const areas = new Map<string, number>();
  for (const c of mine) areas.set(c.area, (areas.get(c.area) ?? 0) + 1);
  // git cherry: "-" marks a commit of ours whose exact patch upstream already has
  const upstreamed = git(repo, "cherry", theirs, ours).split("\n").filter((l) => l.startsWith("- ")).map((l) => l.slice(2));
  return { key, ours, theirs, base, ...counts(repo, ours, theirs)!,
    mine: mine.map((c) => ({ ...c, upstreamed: upstreamed.includes(c.sha) })), incoming: log(`${ours}..${theirs}`, false).map(({ body: _, ...c }) => c),
    areas: [...areas].map(([name, n]) => ({ area: name, commits: n })).sort((a, b) => b.commits - a.commits),
    stat: { files: mineFiles.length, add: mineFiles.reduce((n, f) => n + f.add, 0), del: mineFiles.reduce((n, f) => n + f.del, 0),
      dirs: [...dirs].map(([dir, d]) => ({ dir, ...d })).sort((a, b) => b.add + b.del - a.add - a.del).slice(0, 12) },
    overlap: mineFiles.map((f) => f.path).filter((p) => theirFiles.has(p)) };
}

interface Answer { type: string; noul?: number; score?: number; choice?: string; legend?: Record<string, string>; probabilities?: Record<string, number>; confidence?: number }
/** One request to the decision model, remembered by `key`: the server is shared, and the same pair of commits gets the same answer. */
function ask(root: string, key: string, state: string, questions: string[]): Record<string, Answer> | { error: string } {
  const file = join(root, "out/stack/hints.json");
  const known = existsSync(file) ? JSON.parse(readFileSync(file, "utf8")) as Record<string, Record<string, Answer>> : {};
  if (known[key]) return known[key];
  try {
    const out = execFileSync(DECIDE(), ["ask", "-s", state.slice(0, 24000), ...questions, "--json"], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], timeout: 20000 });
    const answers = (JSON.parse(out) as { answers: Record<string, Answer> }).answers;
    mkdirSync(dirname(file), { recursive: true });
    writeFileSync(file, JSON.stringify({ ...Object.fromEntries(Object.entries(known).slice(-200)), [key]: answers }));
    return answers;
  } catch (e) {
    const err = e as { stderr?: string; message: string };
    return { error: `decision model: ${(err.stderr || err.message).trim().split("\n").at(-1)}` };
  }
}

const level = (a?: Answer) => a?.probabilities && a.legend ? Object.entries(a.probabilities).sort((x, y) => y[1] - x[1]).map(([k, p]) => ({ label: a.legend![k] ?? k, p }))[0] : null;

/** The decision model's reading of a comparison. A hint beside the facts of diff(), never acted on. */
export function hint(root: string, key: string, ours: string, theirs: string) {
  const d = diff(root, key, ours, theirs);
  const state = [`OURS: ${d.ahead} commit(s) not in UPSTREAM`, ...d.mine.slice(0, 40).map((c) => `- ${c.subject}${c.upstreamed ? " [identical patch is in UPSTREAM]" : ""}`),
    `UPSTREAM: ${d.behind} commit(s) not in OURS`, ...d.incoming.slice(0, 40).map((c) => `- ${c.subject}`),
    `OURS changes ${d.stat.files} file(s), +${d.stat.add} -${d.stat.del}`, `Files changed on both sides: ${d.overlap.length}`, ...d.overlap.slice(0, 25).map((p) => `- ${p}`)].join("\n");
  const a = ask(root, `${ours}:${theirs}`, state, [
    "merged = Is every change listed under OURS already present in UPSTREAM in substance?",
    "risk = How likely is rebasing OURS onto UPSTREAM to conflict or break the build? low < medium < high"]);
  if ("error" in a) return a;
  const p = a.merged?.noul ?? null, risk = level(a.risk);
  return { merged: p === null ? null : { p, unsure: p > 0.3 && p < 0.7 }, risk: risk && { ...risk, unsure: (a.risk.confidence ?? 0) < 0.3 } };
}

/** Which source the model would build a mod from, given what sources() found. */
export function hintSource(root: string, id: string, found: ReturnType<typeof sources>) {
  const pin = pins(root)[id];
  const state = JSON.stringify({ mod: id, built_now_from: pin ? { track: pin.track, ref: pin.ref } : "tracked copy in the tree",
    newest_release: found.tags[0]?.ref ?? null,
    local_checkouts: found.locals.map((l) => ({ branch: l.branch, commits_not_upstream: l.ahead, upstream_commits_missing: l.behind, uncommitted_changes: l.dirty })),
    fork_branches: found.branches.map((b) => ({ branch: b.name, commits_not_upstream: b.ahead, upstream_commits_missing: b.behind })),
    open_upstream_pull_requests: found.prs.length }, null, 1);
  const a = ask(root, `source:${id}:${found.main}:${[...found.locals, ...found.branches].map((s) => s.rev).join(",")}`, state, [
    "source = Which source should this mod be built from? stock: upstream's newest release | fork: a branch of the owner's fork | local: the owner's local checkout | pr: an open upstream pull request"]);
  if ("error" in a) return a;
  const s = a.source;
  return s?.choice ? { choice: s.choice, p: s.probabilities?.[s.choice] ?? null, unsure: (s.confidence ?? 0) < 0.3 } : { error: "decision model: no answer" };
}

export interface Bump {
  n: number; at: string; repo: string; kind: "platform" | "local" | "fork";
  /** the checkout whose branch moved (platform, local) or the fork's URL (fork) */
  where: string; branch: string; before: string; after: string; backup: string; pushed?: string; undone?: boolean;
}
const journalFile = (root: string) => join(root, "out/stack/bumps.json");
export const journal = (root: string): Bump[] => existsSync(journalFile(root)) ? JSON.parse(readFileSync(journalFile(root), "utf8")) as Bump[] : [];
function record(root: string, entry: Omit<Bump, "n" | "at">): Bump {
  const all = journal(root), full = { n: (all.at(-1)?.n ?? 0) + 1, at: new Date().toISOString(), ...entry };
  mkdirSync(dirname(journalFile(root)), { recursive: true });
  writeFileSync(journalFile(root), JSON.stringify([...all, full].slice(-40), null, 1));
  return full;
}
const amend = (root: string, n: number, change: Partial<Bump>) =>
  writeFileSync(journalFile(root), JSON.stringify(journal(root).map((b) => b.n === n ? { ...b, ...change } : b), null, 1));
export const stamp = () => new Date().toISOString().replace(/[-:]/g, "").replace("T", "-").slice(0, 15);

export type Source = { local: string } | { fork: string };
export interface BumpResult { what: string; result: "bumped" | "current" | "kept" | "refused"; before?: string; after?: string; detail?: string; n?: number }

/** Rebase (or merge, for a mod set to merge) one of the owner's sources of mod `id` onto upstream's main. A local checkout must be clean
 *  and on a branch, and moves only when the result built; a fork branch is prepared in the cache and waits there for push(). */
export async function bumpMod(root: string, id: string, src: Source, verify: (root: string, dir: string) => Promise<void>, log: (s: string) => void = () => {}): Promise<BumpResult> {
  const stack = need(root), url = modUrl(root, id), repo = cache(root, id), merge = readLocal(root).merge.includes(id);
  git(repo, "fetch", "-q", "--no-tags", url, "+refs/heads/main:refs/up/main");
  const up = git(repo, "rev-parse", "refs/up/main");
  let what: string, branch: string, before: string, dir: string | null = null, fork: string | null = null;
  if ("local" in src) {
    const l = siblings(root, id).find((s) => s.path === src.local);
    what = `${id} ${basename(src.local)}`;
    if (!l) return { what, result: "refused", detail: `${src.local} is not a checkout of ${id} next to this worktree` };
    if (!l.branch) return { what, result: "refused", detail: "it is on no branch (detached HEAD)" };
    if (l.dirty) return { what, result: "refused", detail: "it has uncommitted changes" };
    git(repo, "fetch", "-q", "--no-tags", l.path, `+HEAD:refs/local/${l.name}`);
    [branch, before, dir] = [l.branch, l.rev, l.path];
  } else {
    fork = forkUrl(stack, url);
    what = `${id} ${src.fork} on the fork`;
    if (!fork) return { what, result: "refused", detail: `${STACK_FILE} names no fork` };
    assertOwn(stack, fork);
    const held = siblings(root, id).find((s) => s.branch === src.fork);
    if (held) return { what, result: "refused", detail: `${src.fork} is checked out in ${held.name}: bump that checkout, then push it` };
    git(repo, "fetch", "-q", "--no-tags", fork, `+refs/heads/${src.fork}:refs/fork/${src.fork}`);
    [branch, before] = [src.fork, git(repo, "rev-parse", `refs/fork/${src.fork}`)];
  }
  if (tryGit(repo, "merge-base", "--is-ancestor", up, before) !== null) return { what, result: "current", before };
  const work = join(root, "out/stack/bump", id);
  const drop = () => { tryGit(repo, "worktree", "remove", "--force", work); rmSync(work, { recursive: true, force: true }); tryGit(repo, "worktree", "prune"); };
  drop();
  let after: string;
  try {
    git(repo, "worktree", "add", "-q", "--detach", work, before);
    log(`${what}: ${merge ? "merging" : "rebasing onto"} ${up.slice(0, 8)}`);
    try { git(work, ...(merge ? ["merge", "-q", "--no-edit", up] : ["rebase", "--no-update-refs", up])); } catch (e) {
      const files = (tryGit(work, "diff", "--name-only", "--diff-filter=U") ?? "").split("\n").filter(Boolean);
      const at = merge ? "" : tryGit(work, "log", "-1", "--format=%h %s", "REBASE_HEAD") ?? "";
      return { what, result: "kept", before, detail: files.length ? `conflict${at ? ` at ${at}` : ""} in ${files.join(", ")}` : (e as Error).message };
    }
    log(`${what}: building the result`);
    try { await verify(root, work); } catch (e) {
      return { what, result: "kept", before, detail: `the result does not build:\n${(e as Error).message.trim().split("\n").slice(-12).join("\n")}` };
    }
    after = git(work, "rev-parse", "HEAD");
  } finally { drop(); }
  const backup = `refs/stack-backup/${stamp()}/${branch}`;
  if (dir) {
    const now = siblings(root, id).find((s) => s.path === dir);
    if (!now || now.dirty || now.rev !== before || now.branch !== branch) return { what, result: "refused", before, detail: "the checkout changed while the bump ran" };
    git(repo, "update-ref", `refs/bumped/${basename(dir)}`, after);
    git(dir, "update-ref", backup, before);
    git(dir, "fetch", "-q", "--no-tags", repo, `refs/bumped/${basename(dir)}`);
    git(dir, "reset", "-q", "--hard", after);
  } else {
    git(repo, "update-ref", backup, before);
    git(repo, "update-ref", `refs/bumped/fork/${branch}`, after);
  }
  const entry = record(root, { repo: id, kind: dir ? "local" : "fork", where: dir ?? fork!, branch, before, after, backup });
  return { what, result: "bumped", before, after, n: entry.n, detail: dir ? `backup ${backup}` : "prepared, not pushed" };
}

function ghToken(stack: Stack): Record<string, string> {
  if (!/^https:\/\/github\.com\//.test(stack.fork ?? "")) return {};
  const user = basename(ownerOf(stack.fork!));
  try { return { GH_TOKEN: execFileSync(GH(), ["auth", "token", "-u", user], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] }).trim() }; }
  catch { throw new Error(`gh has no login for ${user} (gh auth token -u ${user}): not pushed`); }
}

/** Push one branch to the owner's fork with a lease on what the fork holds. `confirm` is the commit the owner was shown;
 *  `was`: the commit the fork must still hold (a prepared bump was made from it), else whatever it holds now. */
function pushTo(stack: Stack, from: string, url: string, branch: string, sha: string, confirm: string, was: string | undefined, bad: RegExp | null): string {
  assertOwn(stack, url);
  if (confirm !== sha) throw new Error(`the commit to push is ${sha}, not the confirmed ${confirm || "(none)"}: look again`);
  const there = lsRemote(url);
  if (!there) throw new Error(`${url} cannot be read: not pushed`);
  const expect = there.get(`refs/heads/${branch}`) ?? "";
  if (expect === sha) return `${branch} on ${url} is already ${sha.slice(0, 8)}`;
  if (was !== undefined && expect !== was) throw new Error(`${branch} on ${url} moved since (it holds ${expect.slice(0, 8) || "nothing"}, not ${was.slice(0, 8)}): not pushed, bump again`);
  if (bad) {
    const known = expect && tryGit(from, "cat-file", "-e", `${expect}^{commit}`) !== null;
    const hits = scanCommits(from, [sha, "--not", ...(known ? [expect] : []), "--remotes", "--glob=refs/up/*", "--glob=refs/stack/upstream"], bad);
    if (hits.length) throw new Error(`the privacy scan found these in the commits to push (reword or fix them first): not pushed\n${hitsText(hits)}`);
  }
  const token = ghToken(stack);
  try {
    execFileSync("git", ["-C", from, ...(token.GH_TOKEN ? ["-c", "credential.helper=", "-c", `credential.helper=!${GH()} auth git-credential`] : []),
      "push", "-q", `--force-with-lease=refs/heads/${branch}:${expect}`, url, `${sha}:refs/heads/${branch}`],
    { stdio: ["ignore", "pipe", "pipe"], encoding: "utf8", env: { ...process.env, ...token, GIT_TERMINAL_PROMPT: "0" } });
  } catch (e) {
    throw new Error(`push to ${url} refused: ${((e as { stderr?: string }).stderr ?? String(e)).trim().split("\n").slice(-3).join(" ")}`);
  }
  return `${branch} on ${url}: ${expect ? expect.slice(0, 8) : "new"} to ${sha.slice(0, 8)}`;
}

/** Push the platform branch, a local checkout's branch or a prepared fork bump to the owner's fork. Never to upstream. */
export function push(root: string, target: "platform" | { id: string; src: Source }, confirm: string, opts: { also?: string[]; as?: string } = {}): string {
  const stack = need(root), bad = privacyPatterns(root);
  const pushed = (where: string, branch: string, sha: string) => {
    const last = journal(root).findLast((b) => b.where === where && b.branch === branch && b.after === sha);
    if (last) amend(root, last.n, { pushed: new Date().toISOString() });
  };
  if (target === "platform") {
    const branch = git(root, "rev-parse", "--abbrev-ref", "HEAD"), sha = git(root, "rev-parse", "HEAD");
    if (branch === "HEAD") throw new Error("this worktree is on no branch");
    const done = [pushTo(stack, root, stack.fork ?? "", branch, sha, confirm, undefined, bad)];
    pushed(root, branch, sha);
    for (const b of (opts.also ?? []).filter((x) => x !== branch)) done.push(follow(stack, root, b, sha, confirm, bad));
    return done.join("\n");
  }
  const url = forkUrl(stack, modUrl(root, target.id));
  if (!url) throw new Error(`${STACK_FILE} names no fork`);
  if ("local" in target.src) {
    const path = target.src.local, l = siblings(root, target.id).find((s) => s.path === path);
    if (!l?.branch) throw new Error(`${path} is not a checkout of ${target.id} on a branch`);
    const done = pushTo(stack, l.path, url, opts.as ?? l.branch, l.rev, confirm, undefined, bad);
    pushed(l.path, l.branch, l.rev);
    return done;
  }
  if (opts.as) throw new Error("--as names the fork branch of a local checkout's push; a prepared fork bump goes back to its own branch");
  const branch = target.src.fork, repo = cache(root, target.id);
  const sha = tryGit(repo, "rev-parse", "--verify", "-q", `refs/bumped/fork/${branch}`);
  if (!sha) throw new Error(`no bump of ${branch} is prepared: bump it first`);
  const from = journal(root).findLast((b) => b.kind === "fork" && b.where === url && b.branch === branch && b.after === sha && !b.undone);
  const done = pushTo(stack, repo, url, branch, sha, confirm, from?.before, bad);
  pushed(url, branch, sha);
  // the pick that follows this branch moves with it
  const local = readLocal(root), pick = local.mods[target.id];
  if (pick && bare(pick.url) === bare(url) && pick.track === branch) {
    local.mods[target.id] = { ...pick, rev: sha };
    writeLocal(root, local);
  }
  return done;
}

/** Another platform branch that publishes the same commit (stack.publish.json platform.branches): fast-forward it to
 *  `sha` (in its worktree when one holds it, which must be clean) and push it too. One that has commits `sha` lacks stays. */
function follow(stack: Stack, root: string, branch: string, sha: string, confirm: string, bad: RegExp): string {
  const head = tryGit(root, "rev-parse", "--verify", "-q", `refs/heads/${branch}`);
  if (!head) return `${branch}: no such local branch, not pushed`;
  if (head !== sha) {
    if (tryGit(root, "merge-base", "--is-ancestor", head, sha) === null) return `${branch} has commits ${sha.slice(0, 8)} lacks: not moved, not pushed`;
    const wt = (tryGit(root, "worktree", "list", "--porcelain") ?? "").split("\n\n").find((b) => b.includes(`\nbranch refs/heads/${branch}`))?.match(/^worktree (.*)$/m)?.[1];
    if (wt) {
      if (tryGit(wt, "status", "--porcelain", "--untracked-files=no")) return `${branch}: ${wt} has uncommitted changes, not moved, not pushed`;
      git(wt, "merge", "-q", "--ff-only", sha);
    } else git(root, "update-ref", `refs/heads/${branch}`, sha, head);
  }
  return pushTo(stack, root, stack.fork ?? "", branch, sha, confirm, undefined, bad);
}

/** Take bump `n` back: the branch returns to its backup. A checkout must be clean and still at the bumped commit;
 *  a fork bump that was pushed is pushed back, with `confirm` naming the backup commit. */
export function undo(root: string, n: number, confirm = ""): string {
  const b = journal(root).find((x) => x.n === n);
  if (!b || b.undone) throw new Error(`no bump ${n} to undo`);
  if (b.kind === "fork") {
    const stack = need(root), repo = cache(root, b.repo);
    const done = b.pushed ? pushTo(stack, repo, b.where, b.branch, b.before, confirm, b.after, null) : "nothing was pushed";
    tryGit(repo, "update-ref", "-d", `refs/bumped/fork/${b.branch}`);
    amend(root, n, { undone: true });
    return `${b.branch}: ${done}`;
  }
  if (git(b.where, "--no-optional-locks", "status", "--porcelain", "--untracked-files=no")) throw new Error(`${b.where} has uncommitted changes: not touched`);
  if (git(b.where, "rev-parse", "HEAD") !== b.after || git(b.where, "rev-parse", "--abbrev-ref", "HEAD") !== b.branch)
    throw new Error(`${b.where} is no longer at the bumped commit ${b.after.slice(0, 8)} of ${b.branch}: not touched (the backup is ${b.backup})`);
  git(b.where, "reset", "-q", "--hard", b.before);
  amend(root, n, { undone: true });
  return `${b.branch} in ${b.where} is back at ${b.before.slice(0, 8)}${b.pushed ? "; the fork still has the bumped commit until you push again" : ""}`;
}

/** Record a platform rebase so it can be undone like any other bump. */
export function recordPlatform(root: string, branch: string, before: string, after: string): Bump {
  const backup = `refs/stack-backup/${stamp()}/${branch}`;
  git(root, "update-ref", backup, before);
  return record(root, { repo: "platform", kind: "platform", where: root, branch, before, after, backup });
}
