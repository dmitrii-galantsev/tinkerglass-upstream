// tg dev stack: keep this branch on upstream's main and its mods on the sources picked for them.
// `refresh` rebases the branch and moves the pins, each step only when it verifies; whatever fails
// stays where it was. `pick` chooses where a mod comes from on this machine. Nothing is pushed
// except by `push`, to the owner's fork, and no checkout of the owner's is written except by a
// `bump` or `undo` of that checkout.
import { spawnSync } from "node:child_process";
import { existsSync, lstatSync, mkdirSync, readFileSync, readlinkSync, realpathSync, renameSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { act, dev, ROOT } from "./registry.ts";
import { targetPlatform } from "../../core/src/contract.ts";
import { bumpMod, diff, forkUrl, hint, hintSource, journal, modUrl, ownerOf, platform, push, recordPlatform, siblings, sources, undo, type BumpResult, type Source } from "./stack-src.ts";
import { checkout, git, LOCAL_FILE, modId, pins, pristine, readLocal, readStack, STACK_FILE, syncStock, writeLocal, writeStack, type Stack, type StockMod } from "./stock.ts";

const HELP = `tg dev stack: this branch's upstream base and where each mod comes from
(pins in ${STACK_FILE}; this machine's picks in ${LOCAL_FILE}, untracked)

  tg dev stack                         the base and what the build uses for each mod (offline)
  tg dev stack refresh [--dry-run] [--no-base] [--no-mods] [--manual] [--local]
                                       rebase onto upstream's main (merges keep their resolution), move every pin to
                                       its newest commit; each step is verified, a failed one changes nothing.
                                       --manual: a conflict stays stopped in out/stack/rebase (rerere on) for you
                                       --local: a branch pin takes that branch in the mod's checkout
                                       (stack.publish.json tracks.<id>.repo), pushed or not, and says to push it first
  tg dev stack pick <id> release | tag <vX.Y.Z> | pr <n> | branch <url> <name> | local <checkout> | tree
                                       where mod <id> comes from: upstream's newest release, one
                                       release, a pull request, a branch (upstream's or the fork's),
                                       a checkout of yours (a symlink, never written), the tracked copy
  tg dev stack use <id> <checkout> | --stock      short for pick local, and back
  tg dev stack off <id> [--undo]       leave a mod out of pack, and of a try or install from the page
  tg dev stack sources <id>            every source of a mod and its distance from upstream (fetches; gh for pull requests)
  tg dev stack platform                the worktrees' branches against upstream, the fork, upstream's pull requests
  tg dev stack diff <id|platform> <ours> <theirs>   commits on each side, what ours changes, files both changed
  tg dev stack hint <id|platform> <ours> <theirs>   the decision model's reading of that comparison (decide)
  tg dev stack bump platform | all | <id> local <checkout> | <id> fork <branch>
                                       rebase onto upstream; a checkout must be clean and moves only
                                       when the result builds (backup in refs/stack-backup); a fork
                                       branch is prepared and waits for push. --merge <id> on|off: merge instead
  tg dev stack push platform | <id> local <checkout> [--as=<branch>] | <id> fork <branch> --confirm=<commit>
                                       to the fork of ${STACK_FILE}, with a lease; never to upstream. platform also
                                       fast-forwards and pushes the other branches of stack.publish.json platform.branches;
                                       --as names a new fork branch; the commits' messages and added lines pass the privacy scan
  tg dev stack undo <n> [--confirm=<commit>]      take bump n back (tg dev stack bumps lists them)
  tg dev stack pack [id...]            a core-only bundle and one archive per mod, for mod plan and mod apply
  tg dev stack gui [--port=8177] [--open]         all of the above as a page on 127.0.0.1

Publishing (host details in stack.publish.json, untracked; nothing pushes or publishes without --confirm):
  tg dev stack tracks [--goggles=<pair>] [--offline]
                                       every track: pin, fork tip, local checkout, release tag, site, goggles,
                                       with flags (unpushed, dirty, behind, version not bumped, asset differs)
  tg dev stack apply <branch> [--base=<commit>] [--confirm]
                                       cherry-pick a platform branch's missing commits here, one by one
  tg dev stack scrub [--base=<commit>] [--confirm]
                                       replace the privacy scan's words in the commits since the base (default: the
                                       fork tip's merge-base) with stack.publish.json's "scrub" map; the tip's tree is kept
  tg dev stack sync <id> [--repo=<checkout>] [--to=<commit>] [--base=<commit>] [--confirm]
                                       bring mods/<id> to the fork's commit and rebuild its web pages here
  tg dev stack merge <id> <branch>... --name=<new branch> [--into=<commit>] [--version=<v>] [--repo=<checkout>] [--confirm]
                                       merge feature branches onto --into (default the checkout's HEAD) in a scratch
                                       worktree; --version sets it everywhere it is asserted and resolves conflicts that
                                       differ only in versions; lists files where the merge differs from a text merge
  tg dev stack version <id> <version> [--repo=<checkout>] [--message=<msg>] [--confirm]
                                       set a mod's version in mod.json, tests, headers and the README; commit
  tg dev stack squash <branch> <base> [--name=<branch>] [--message=<msg>] [--dry-run]
                                       one commit on base with the same change; checks tree or patch equality
  tg dev stack release <id> --zip=<mod zip> [--commit=<c>] [--repo=<checkout>] [--notes=<file>] [--title=<template>] [--not-latest] [--confirm]
                                       tag and GitHub release on the fork, Actions off around the tag push,
                                       asset downloaded back and compared; titled "{name} {version}", marked latest
  tg dev stack site [build|stage|upload|publish|verify ...] [--work=<dir>] [--confirm]
                                       the site release: build and stage with the privacy scan (files and our
                                       commits); with --confirm also upload, publish (live tree backed up) and
                                       verify; --work keeps a variant's build and stage apart

Examples:
  tg dev stack refresh --dry-run
  tg dev stack pick analog pr 21
  tg dev stack use analog ../tinkerglass-mod-analog-grade
  tg dev stack bump analog local ../tinkerglass-mod-analog-grade
  tg dev stack sources analog --json
  tg dev stack tracks --goggles=<pair>
  tg dev stack apply users/<you>/feature             (then --confirm)
  tg dev stack sync screencast --to=fork/users/<you>/cast   (then --confirm)
  tg dev stack site                                  (build and stage only; --confirm publishes)`;

export interface Step {
  what: string;
  /** current: nothing to do. updated: moved. kept: a newer one exists and failed, the old one stays. pending: --dry-run. */
  result: "current" | "updated" | "kept" | "pending";
  from?: string;
  to?: string;
  detail?: string;
}

const short = (rev: string) => rev.slice(0, 8);
const tail = (s: string, n = 15) => s.trim().split("\n").slice(-n).join("\n");
const need = (root: string): Stack => {
  const stack = readStack(root);
  if (!stack) throw new Error(`no ${STACK_FILE} in ${root}`);
  return stack;
};

function sh(root: string, cmd: string): { ok: boolean; output: string } {
  const r = spawnSync(cmd, { cwd: root, shell: true, encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
  return { ok: r.status === 0, output: `${r.stdout ?? ""}${r.stderr ?? ""}` };
}

const dirty = (root: string) => git(root, "status", "--porcelain", "--untracked-files=no");

const SCRATCH = "out/stack/rebase";
const RERERE = ["-c", "rerere.enabled=true", "-c", "rerere.autoupdate=true"];

function gitRun(cwd: string, env: Record<string, string>, ...args: string[]): { ok: boolean; output: string } {
  const r = spawnSync("git", ["-C", cwd, ...args], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: { ...process.env, GIT_EDITOR: "true", ...env } });
  return { ok: r.status === 0, output: `${r.stdout ?? ""}${r.stderr ?? ""}` };
}

/** The rebase todo that puts `from..head` on a line without losing what a merge's author resolved: the commits in the order
 *  the history was made (a merge's side after the first-parent line up to it), and after each side an `exec` that makes the
 *  tree the merge's own. Plain `git rebase` would drop the merge and with it the resolution. */
function linearTodo(root: string, from: string, head: string): string[] {
  const parents = new Map<string, string[]>();
  for (const l of git(root, "rev-list", "--parents", `${from}..${head}`).split("\n").filter(Boolean)) { const [c, ...p] = l.split(" "); parents.set(c, p); }
  const todo: string[] = [], seen = new Set<string>();
  let picks = 0;
  const walk = (tip: string, within: Set<string>) => {
    const chain: string[] = [];
    for (let c: string | undefined = tip; c && within.has(c) && !seen.has(c); c = parents.get(c)![0]) chain.push(c);
    for (const c of chain.reverse()) {
      seen.add(c);
      const ps = parents.get(c)!;
      if (ps.length < 2) { todo.push(`pick ${c}`); picks++; continue; }
      for (const side of ps.slice(1)) walk(side, new Set(git(root, "rev-list", side, "--not", ps[0], from).split("\n").filter(Boolean)));
      if (picks) todo.push(`exec git read-tree --reset -u ${c} && git commit -q --amend --no-edit --allow-empty`);
    }
  };
  walk(head, new Set(parents.keys()));
  return todo;
}

const conflictAt = (dir: string) => {
  const files = git(dir, "diff", "--name-only", "--diff-filter=U").split("\n").filter(Boolean);
  const at = (() => { try { return git(dir, "log", "-1", "--format=%h %s", "REBASE_HEAD"); } catch { return ""; } })();
  return { files, at };
};

function rebase(root: string, stack: Stack, dryRun: boolean, log: (s: string) => void, manual = false): Step {
  const what = `base ${stack.upstream.branch}`;
  git(root, "fetch", "-q", "--no-tags", stack.upstream.url, `+refs/heads/${stack.upstream.branch}:refs/stack/upstream`);
  const up = git(root, "rev-parse", "refs/stack/upstream"), head = git(root, "rev-parse", "HEAD");
  const from = git(root, "merge-base", head, up);
  if (from === up) return { what, result: "current", to: up };
  const news = git(root, "rev-list", "--count", `${from}..${up}`), mine = git(root, "rev-list", "--count", `${up}..${head}`);
  const merges = git(root, "rev-list", "--merges", `${from}..${head}`).split("\n").filter(Boolean);
  if (dryRun) return { what, result: "pending", from, to: up, detail: `${news} new upstream commit(s), ${mine} of ours to rebase${merges.length ? `, ${merges.length} merge(s) kept by linearizing on the old base first` : ""}` };
  log(`rebasing ${mine} commit(s) onto ${short(up)} (${news} new upstream)${merges.length ? `, ${merges.length} merge(s) linearized first` : ""}`);
  const kept = (detail: string): Step => ({ what, result: "kept", from, to: up, detail });
  const wt = join(root, SCRATCH);
  const dropScratch = () => { try { git(root, "worktree", "remove", "--force", wt); } catch { /* not there */ } rmSync(wt, { recursive: true, force: true }); try { git(root, "worktree", "prune"); } catch { /* nothing */ } };
  const useScratch = (): string | null => {
    if (existsSync(wt)) {
      let stopped = false;
      try { stopped = existsSync(resolve(wt, git(wt, "rev-parse", "--git-path", "rebase-merge"))) || existsSync(resolve(wt, git(wt, "rev-parse", "--git-path", "rebase-apply"))); } catch { /* not a worktree */ }
      if (stopped) return null;
      dropScratch();
    }
    mkdirSync(dirname(wt), { recursive: true });
    git(root, "worktree", "add", "-q", "--detach", wt, head);
    return wt;
  };
  const stoppedMessage = (where: string, pass: string, then: string) => {
    const { files, at } = conflictAt(where);
    return kept([`conflict at ${at} in ${files.join(", ")} (${pass})`,
      `the rebase is stopped in ${where} with rerere on; the branch is still at ${short(head)}`,
      `  cd ${where}`, "  resolve the files, git add them, then: git -c rerere.enabled=true rebase --continue", ...then.split("\n")].join("\n"));
  };
  const verifyText = stack.verify.length ? `then run stack.json's verify commands (${stack.verify.join("; ")})` : "";
  let tip = head;
  const work = manual ? useScratch() : null;
  if (manual && !work) return kept(`a rebase is already stopped in ${wt}: finish it there, or remove it with git worktree remove --force ${wt}`);
  const linearDir = work ?? (merges.length ? useScratch() : null);
  if (merges.length) {
    if (!linearDir) return kept(`a rebase is already stopped in ${wt}: finish it there, or remove it with git worktree remove --force ${wt}`);
    const todo = join(dirname(wt), "rebase-todo.txt");
    writeFileSync(todo, linearTodo(root, from, head).join("\n") + "\n");
    const r = gitRun(linearDir, { GIT_SEQUENCE_EDITOR: `cp ${todo}` }, ...RERERE, "rebase", "-i", "--no-ff", from);
    rmSync(todo, { force: true });
    if (!r.ok) {
      if (manual) return stoppedMessage(linearDir, "linearizing the merges on the old base",
        `  when it finishes: check that git diff ${short(head)} HEAD is empty (the old tip's tree), then git rebase ${short(up)}`);
      const c = conflictAt(linearDir);
      dropScratch();
      return kept(c.files.length ? `conflict at ${c.at} in ${c.files.join(", ")} while linearizing the merges on the old base; tg dev stack refresh --manual leaves it stopped for you` : tail(r.output));
    }
    tip = git(linearDir, "rev-parse", "HEAD");
    if (git(root, "rev-parse", `${tip}^{tree}`) !== git(root, "rev-parse", `${head}^{tree}`)) {
      dropScratch();
      return kept(`linearizing the merges on the old base gave ${short(tip)}, whose tree is not the old tip's; nothing moved`);
    }
  }
  const candidateOf = (): string | Step => {
    if (manual) {
      const r = gitRun(work!, {}, ...RERERE, "rebase", "--no-update-refs", up);
      if (!r.ok) return stoppedMessage(work!, "onto upstream", `  when it finishes: git -C ${root} reset --hard $(git -C ${work} rev-parse HEAD)${verifyText ? `, ${verifyText}` : ""}`);
      const done = git(work!, "rev-parse", "HEAD");
      dropScratch();
      git(root, "reset", "-q", "--hard", done);
      return done;
    }
    if (tip !== head) git(root, "reset", "-q", "--hard", tip);
    try { git(root, "rebase", "--no-update-refs", up); } catch (e) {
      const { files, at } = conflictAt(root);
      try { git(root, "rebase", "--abort"); } catch { /* none running */ }
      git(root, "reset", "-q", "--hard", head);
      dropScratch();
      return kept(files.length ? `conflict at ${at} in ${files.join(", ")}; resolve by hand: git rebase ${short(up)}, or tg dev stack refresh --manual` : (e as Error).message);
    }
    dropScratch();
    return git(root, "rev-parse", "HEAD");
  };
  const result = candidateOf();
  if (typeof result !== "string") return result;
  const candidate = git(root, "rev-parse", "HEAD");
  const back = (why: string): Step => {
    git(root, "reset", "-q", "--hard", head);
    return { what, result: "kept", from, to: up, detail: `${why}\nthe rebased commits are ${candidate} (git reset --hard ${short(candidate)} to fix them there)` };
  };
  for (const cmd of stack.verify) {
    log(`verify: ${cmd}`);
    const r = sh(root, cmd);
    if (!r.ok) return back(`${cmd} failed after the rebase:\n${tail(r.output)}`);
  }
  // the contract headers have a keep-ours merge driver: a rebase leaves them stale and the build rewrites them
  const changed = git(root, "diff", "--name-only", "HEAD").split("\n").filter(Boolean);
  const generated = changed.filter((f) => f === "device/sdk/tg_contract.h" || /^mods\/[^/]+\/gen\/[^/]+\.h$/.test(f));
  if (generated.length !== changed.length) return back(`verify changed tracked files: ${changed.join(", ")}`);
  if (generated.length) git(root, "commit", "-q", "-m", "sdk: regenerate the contract headers", "-m", "The rebase kept the base's copies; the build rewrote them.", "--", ...generated);
  const branch = git(root, "rev-parse", "--abbrev-ref", "HEAD");
  const entry = branch === "HEAD" ? null : recordPlatform(root, branch, head, git(root, "rev-parse", "HEAD"));
  return { what, result: "updated", from, to: up, detail: `${mine} commit(s) rebased, ${news} new upstream${entry ? `; backup ${entry.backup}` : ""}` };
}

/** The newest commit a pin's track names: the highest vX.Y.Z tag, a pull request's head, a branch; a "tag" pin stays. */
export function resolveMod(mod: StockMod): { ref: string; rev: string } {
  if (mod.track === "tag") return { ref: mod.ref, rev: mod.rev };
  const refs = new Map(git(".", "ls-remote", mod.url).split("\n").map((l) => l.split("\t").reverse() as [string, string]));
  const pr = /^pr:(\d+)$/.exec(mod.track);
  if (pr || mod.track !== "release") {
    const rev = refs.get(pr ? `refs/pull/${pr[1]}/head` : `refs/heads/${mod.track}`);
    if (!rev) throw new Error(`${mod.url} has no ${pr ? `pull request ${pr[1]}` : `branch ${mod.track}`}`);
    return { ref: pr ? `#${pr[1]}` : mod.track, rev };
  }
  const tags = [...refs.keys()].map((r) => /^refs\/tags\/(v(\d+)\.(\d+)\.(\d+))$/.exec(r)).filter((m) => !!m)
    .sort((a, b) => Number(a[2]) - Number(b[2]) || Number(a[3]) - Number(b[3]) || Number(a[4]) - Number(b[4]));
  const tag = tags.at(-1)?.[1];
  if (!tag) throw new Error(`${mod.url} has no vX.Y.Z tag`);
  return { ref: tag, rev: refs.get(`refs/tags/${tag}^{}`) ?? refs.get(`refs/tags/${tag}`)! };
}

/** A candidate compiles, links and packs against this tree's platform, alone. */
async function buildAlone(root: string, dir: string): Promise<void> {
  const { build } = await import("./build.ts");
  await build(root, { externalMod: dir, out: join(root, "out/stack/build") });
}

export interface RefreshOptions {
  dryRun?: boolean;
  base?: boolean;
  mods?: boolean;
  /** a conflict leaves the rebase stopped in a scratch worktree instead of aborting it */
  manual?: boolean;
  /** a pin on a branch moves to that branch in the mod's checkout (stack.publish.json tracks.<id>.repo), pushed or not */
  local?: boolean;
  verifyMod?: (root: string, dir: string) => Promise<void>;
  log?: (s: string) => void;
}

/** `refresh --local`: the head of a branch pin's branch in the mod's checkout (stack.publish.json tracks.<id>.repo).
 *  A mod is pushed before the platform that pins it, so the pin has to be able to name a commit only the checkout has. */
async function checkoutHead(root: string, id: string, mod: StockMod): Promise<{ repo: string; named: string; rev: string } | null> {
  // `named` is the path as stack.publish.json writes it: the step's text goes into a commit message, and the absolute
  // path would carry the home directory
  if (mod.track === "tag" || mod.track === "release" || mod.track.startsWith("pr:")) return null;
  const { readPublish } = await import("./stack-publish.ts");
  const p = readPublish(root).tracks?.[id]?.repo;
  if (!p) return null;
  const repo = resolve(dirname(root), p.startsWith("../") ? p.slice(3) : p);
  try { return { repo, named: p, rev: git(repo, "rev-parse", "--verify", "-q", `refs/heads/${mod.track}`) }; }
  catch { return null; }
}

export async function refresh(root: string, opts: RefreshOptions = {}): Promise<Step[]> {
  const log = opts.log ?? (() => {});
  const stack = need(root), local = readLocal(root);
  if (!opts.dryRun && dirty(root)) throw new Error(`the tree has uncommitted changes; commit them first:\n${dirty(root)}`);
  const steps: Step[] = [];
  if (opts.base !== false) steps.push(rebase(root, stack, !!opts.dryRun, log, !!opts.manual));
  if (opts.mods === false) return steps;
  // stack.json's pins move and are committed; this machine's picks move in their own file
  const move = async (kind: "mod" | "pick", mods: Record<string, StockMod>): Promise<Step[]> => {
    const moved: Step[] = [];
    for (const [id, mod] of Object.entries(mods)) {
      const what = `${kind} ${id}`;
      let to: { ref: string; rev: string };
      const here = opts.local ? await checkoutHead(root, id, mod) : null;
      let fork: string | null = null;
      try {
        if (here) {
          to = { ref: mod.track, rev: here.rev };
          try { fork = resolveMod(mod).rev; } catch { fork = null; }
        } else to = resolveMod(mod);
      } catch (e) { steps.push({ what, result: "kept", from: mod.ref, detail: (e as Error).message }); continue; }
      if (to.rev === mod.rev) { steps.push({ what, result: "current", to: mod.ref }); continue; }
      const names = to.ref === mod.ref ? [`${mod.ref} ${short(mod.rev)}`, `${to.ref} ${short(to.rev)}`] : [mod.ref, to.ref];
      if (opts.dryRun) { steps.push({ what, result: "pending", from: names[0], to: names[1] }); continue; }
      const dir = join(root, "out/stack", `${id}-${short(to.rev)}`);
      try {
        log(`${id}: checking ${to.ref} (${short(to.rev)})`);
        checkout(here?.repo ?? mod.url, to.rev, dir);
        if (modId(dir) !== id) throw new Error(`it holds mod ${JSON.stringify(modId(dir))}`);
        await (opts.verifyMod ?? buildAlone)(root, dir);
      } catch (e) {
        steps.push({ what, result: "kept", from: names[0], to: names[1], detail: `${to.ref} (${short(to.rev)}) does not build here:\n${tail((e as Error).message)}` });
        continue;
      } finally { rmSync(dir, { recursive: true, force: true }); }
      const unpushed = here && fork !== to.rev ? `; not on the fork's ${mod.track} yet: tg dev stack push ${id} local ${here.named} before the platform` : "";
      const step: Step = { what, result: "updated", from: names[0], to: names[1], detail: `${mod.url}/compare/${short(mod.rev)}...${short(to.rev)}${unpushed}` };
      mods[id] = { ...mod, ...to };
      steps.push(step);
      moved.push(step);
    }
    return moved;
  };
  const moved = await move("mod", stack.mods);
  if (moved.length) {
    writeStack(root, stack);
    const ids = moved.map((s) => s.what.slice(4));
    git(root, "commit", "-q", "-m", `mods: update stock ${ids.join(", ")}`.slice(0, 72),
      "-m", moved.map((s) => `${s.what.slice(4)} ${s.from} to ${s.to}: ${s.detail}`).join("\n"), "--", STACK_FILE);
  }
  const picks = await move("pick", local.mods);
  if (picks.length) writeLocal(root, { ...readLocal(root), mods: local.mods });
  if (moved.length || picks.length) syncStock(root, log);
  return steps;
}

export type Choice = { kind: "release" } | { kind: "tree" } | { kind: "tag"; ref: string } | { kind: "pr"; number: number }
  | { kind: "branch"; url: string; ref: string } | { kind: "local"; path: string };

/** Choose where mod `id` comes from on this machine. Only a symlink in mods-external and stack.local.json change. */
export function pick(root: string, id: string, choice: Choice): string {
  const stack = need(root), local = readLocal(root);
  if (!/^[a-z][a-z0-9_]{1,31}$/.test(id)) throw new Error(`${id} is not a mod id`);
  const link = join(root, "mods-external", id);
  const kind = (() => { try { return lstatSync(link).isSymbolicLink() ? "link" : "dir"; } catch { return "none"; } })();
  const was = local.mods[id];
  if (choice.kind === "local") {
    const dir = resolve(choice.path);
    if (modId(dir) !== id) throw new Error(`${choice.path} holds ${modId(dir) ? `mod ${modId(dir)}` : "no mod.json"}, not ${id}`);
    if (dir.startsWith(join(root, "mods-external") + "/")) throw new Error(`${choice.path} is already in mods-external and is used as it is`);
    if (kind === "link") unlinkSync(link);
    // a stock checkout nobody changed is ours to delete, anything else is someone's work
    else if (kind === "dir" && !pristine(link)) throw new Error(`${relative(root, link)} is not an unchanged stock checkout; move or delete it first`);
    else rmSync(link, { recursive: true, force: true });
    mkdirSync(dirname(link), { recursive: true });
    // relative for a sibling of this worktree (the pair can move together), absolute elsewhere
    const to = dir.startsWith(dirname(root) + "/") ? relative(dirname(link), dir) : dir;
    symlinkSync(to, link);
    if (was) { delete local.mods[id]; writeLocal(root, local); }   // one choice at a time
    return `${id}: ${relative(root, link)} -> ${to}`;
  }
  const url = modUrl(root, id);
  const remote = () => new Map(git(".", "ls-remote", choice.kind === "branch" ? choice.url : url).split("\n").map((l) => l.split("\t").reverse() as [string, string]));
  if (choice.kind === "release") {
    if (!stack.mods[id]) throw new Error(`${STACK_FILE} pins no release of ${id}; pick a tag, or add it there`);
    delete local.mods[id];
  } else if (choice.kind === "tree") {
    if (stack.mods[id]) throw new Error(`${id} is pinned in ${STACK_FILE}: its tracked copy is not built`);
    delete local.mods[id];
  } else if (choice.kind === "tag") {
    const rev = remote().get(`refs/tags/${choice.ref}^{}`) ?? remote().get(`refs/tags/${choice.ref}`);
    if (!rev) throw new Error(`${url} has no tag ${choice.ref}`);
    local.mods[id] = { url, track: "tag", ref: choice.ref, rev };
  } else if (choice.kind === "pr") {
    const rev = remote().get(`refs/pull/${choice.number}/head`);
    if (!rev) throw new Error(`${url} has no pull request ${choice.number}`);
    local.mods[id] = { url, track: `pr:${choice.number}`, ref: `#${choice.number}`, rev };
  } else {
    if (![url, forkUrl(stack, url)].includes(choice.url.replace(/\.git$/, ""))) throw new Error(`${choice.url} is neither upstream's repository of ${id} nor the fork's`);
    const rev = remote().get(`refs/heads/${choice.ref}`);
    if (!rev) throw new Error(`${choice.url} has no branch ${choice.ref}`);
    local.mods[id] = { url: choice.url, track: choice.ref, ref: choice.ref, rev };
  }
  if (kind === "link") unlinkSync(link);
  writeLocal(root, local);
  let state;
  try { state = syncStock(root).find((s) => s.id === id); } catch (e) {
    // a pick that cannot be checked out is not kept
    if (was) local.mods[id] = was; else delete local.mods[id];
    writeLocal(root, local);
    throw e;
  }
  if (state && state.state !== "stock") throw new Error(`${id} still comes from ${relative(root, state.dir)} (${state.state}); move or delete that directory`);
  const now = pins(root)[id];
  return now ? `${id}: ${label(stack, now)}` : `${id}: the tracked copy`;
}

/** Short for pick local, and back to the pin (or the tracked copy). */
export const use = (root: string, id: string, target: string | null): string =>
  pick(root, id, target !== null ? { kind: "local", path: target } : readStack(root)?.mods[id] ? { kind: "release" } : { kind: "tree" });

const kindOf = (mod: StockMod) => mod.track === "release" ? "release" : mod.track === "tag" ? "tag" : mod.track.startsWith("pr:") ? "pr" : "branch";
const label = (stack: Stack, mod: StockMod) => ({ release: `stock ${mod.ref}`, tag: `release ${mod.ref}`, pr: `pull request ${mod.ref}`,
  branch: `${mod.ref} of ${ownerOf(mod.url) === ownerOf(stack.upstream.url) ? "upstream" : "the fork"}` })[kindOf(mod)];

export async function status(root: string) {
  const stack = need(root), local = readLocal(root);
  const states = syncStock(root, () => {});
  const { selectBuildMods, trackedBuildModDirs } = await import("./build.ts");
  const tracked = new Set(trackedBuildModDirs(root).map(modId));
  const mods = selectBuildMods(root, {}).filter(({ manifest }) => !manifest.id.startsWith("core.")).map(({ dir, manifest }) => {
    const id = manifest.id, pin = pins(root)[id], st = states.find((x) => x.id === id);
    const inTree = dir.startsWith(join(root, "mods") + "/");
    const link = (() => { try { return readlinkSync(dir); } catch { return undefined; } })();
    const kind = st ? (st.state === "stock" ? kindOf(pin) : st.state) : inTree ? "tree" : "local";
    return { id, name: manifest.name, version: manifest.version, kind, source: kind === "tree" ? "tracked copy" : kind === "local" || kind === "modified" ? link ?? relative(root, dir) : label(stack, pin),
      ...(st?.state === "stock" ? { ref: pin.ref, rev: pin.rev, url: pin.url } : {}), dir: relative(root, dir), path: realpathSync(dir), ...(link ? { link } : {}),
      stock: stack.mods[id]?.ref ?? null, picked: !!local.mods[id], tracked: tracked.has(id), off: local.off.includes(id) };
  });
  // offline: upstream as the last refresh or platform check saw it
  const seen = (() => { try { return git(root, "rev-parse", "--verify", "-q", "refs/stack/upstream"); } catch { return ""; } })();
  const base = seen ? git(root, "merge-base", "HEAD", seen) : undefined;
  return { branch: git(root, "rev-parse", "--abbrev-ref", "HEAD"), head: git(root, "rev-parse", "HEAD"), upstream: stack.upstream, fork: stack.fork ?? null,
    dirty: !!dirty(root), ...(base ? { base, seen, ahead: Number(git(root, "rev-list", "--count", `${base}..HEAD`)), behind: Number(git(root, "rev-list", "--count", `${base}..${seen}`)) } : {}),
    mods, merge: local.merge, bumps: journal(root).filter((b) => !b.undone).slice(-12) };
}

/** A core-only bundle and one archive per mod under out/stack/install: what mod plan and mod apply take. */
export async function pack(root: string, ids: string[], log: (s: string) => void = () => {}) {
  const { build, packMod, selectBuildMods } = await import("./build.ts");
  const { buildPanel } = await import("./panel-build.ts");
  const out = join(root, "out/stack/install");
  rmSync(out, { recursive: true, force: true });
  mkdirSync(out, { recursive: true });
  const wanted = ids.length ? ids : (await status(root)).mods.filter((m) => !m.off).map((m) => m.id);
  log("building the core-only bundle");
  const core = await build(root, { coreOnly: true, out: join(out, "core") });
  const mods = [];
  for (const { dir, manifest } of selectBuildMods(root, { only: wanted }).filter(({ manifest: m }) => !m.id.startsWith("core."))) {
    log(`packing ${manifest.id} ${manifest.version} from ${relative(root, dir)}`);
    const r = await packMod(root, dir, manifest.web?.panel ? await buildPanel(root, dir) : undefined, undefined, targetPlatform());
    const zip = join(out, `${manifest.id}.zip`);
    renameSync(join(root, r.zips[0]), zip);
    mods.push({ id: manifest.id, version: manifest.version, zip });
  }
  return { core: resolve(root, core.zip), version: core.version, mods };
}

/** refresh, then a bump of every source of ours that is in use: a linked sibling checkout, a picked fork branch. Each on its own. */
export async function bumpAll(root: string, opts: RefreshOptions = {}): Promise<{ steps: Step[]; bumps: BumpResult[] }> {
  const stack = need(root), log = opts.log ?? (() => {});
  let steps: Step[];
  try { steps = await refresh(root, opts); } catch (e) { steps = [{ what: "base and pins", result: "kept", detail: (e as Error).message }]; }
  const bumps: BumpResult[] = [];
  for (const m of (await status(root)).mods) {
    const pin = readLocal(root).mods[m.id];
    const src: Source | null = m.kind === "local" && siblings(root, m.id).some((s) => s.path === m.path) ? { local: m.path }
      : m.kind === "branch" && pin && ownerOf(pin.url) === ownerOf(stack.fork ?? "") ? { fork: pin.track } : null;
    if (!src) continue;
    try { bumps.push(await bumpMod(root, m.id, src, opts.verifyMod ?? buildAlone, log)); }
    catch (e) { bumps.push({ what: m.id, result: "kept", detail: (e as Error).message }); }
  }
  return { steps, bumps };
}

const fmt = (v?: string) => (v?.length === 40 ? short(v) : v ?? "?");
const stepLine = (s: Step) => `${s.what}: ${{ current: `current (${fmt(s.to)})`, updated: `updated ${fmt(s.from)} -> ${fmt(s.to)}`,
  kept: `KEPT at ${fmt(s.from)}`, pending: `would move ${fmt(s.from)} -> ${fmt(s.to)}` }[s.result]}${s.detail ? `\n    ${s.detail.replaceAll("\n", "\n    ")}` : ""}`;
const bumpLine = (b: BumpResult) => `${b.what}: ${b.result}${b.after ? ` ${fmt(b.before)} -> ${fmt(b.after)}` : ""}${b.detail ? `\n    ${b.detail.replaceAll("\n", "\n    ")}` : ""}`;

/** The verb's words and its `--name[=value]` flags: the verbs take different flags, listed in HELP, so the stack
 *  command reads them itself rather than declaring each to Commander. */
function stackArgs(tokens: string[]): { pos: string[]; flags: Map<string, string | true> } {
  const pos: string[] = [], flags = new Map<string, string | true>();
  for (const t of tokens) {
    if (!t.startsWith("--")) { pos.push(t); continue; }
    const eq = t.indexOf("=");
    if (eq < 0) flags.set(t.slice(2), true);
    else flags.set(t.slice(2, eq), t.slice(eq + 1));
  }
  return { pos, flags };
}

dev.command("stack").description("this branch's upstream base and where each mod comes from: show, refresh (verified, last good kept), pick a release, branch, pull request or local checkout per mod, compare and bump branches, or serve it all as a local page; tg dev stack help lists the verbs and their flags (--name=value)")
  .argument("[verb]", "refresh | pick | use | sources | platform | diff | hint | bump | push | undo | pack | gui | tracks | apply | scrub | sync | merge | version | squash | release | site | help")
  .argument("[args...]", "the verb's words and flags")
  .allowUnknownOption()
  .passThroughOptions()
  .action(act(async ({ args, out, json }) => {
    const a = { ...stackArgs(args), json };
    const [named = "status", ...rest] = a.pos;
    const verb = a.flags.has("help") ? "help" : named;   // Commander passes a verb's --help on; the verb must not run
    const log = a.json ? (s: string) => out("", { log: s }) : (s: string) => out(s);
    const flag = (name: string) => { const v = a.flags.get(name); return typeof v === "string" ? v : ""; };
    const done = (message: string, data: object = {}) => { out(message, { ok: true, message, ...data }); return 0; };
    const tracksCmd = async () => {
      const P = await import("./stack-publish.ts");
      const rows = P.tracks(ROOT, { goggles: flag("goggles") || undefined, site: !a.flags.has("offline"), fetch: !a.flags.has("offline") });
      out(P.tracksTable(rows), { ok: true, tracks: rows });
      return 0;
    };
    const srcOf = (kind: string, value: string): Source => {
      if (kind === "local" && value) return { local: resolve(value) };
      if (kind === "fork" && value) return { fork: value };
      throw new Error(`name the source: <id> local <checkout>, or <id> fork <branch>\n  tg dev stack ${verb} analog local ../tinkerglass-mod-analog-grade`);
    };
    switch (verb) {
      case "help": return done(HELP, { help: HELP });
      case "tracks": return tracksCmd();
      case "status": {
        if (a.flags.has("tracks")) return tracksCmd();
        const s = await status(ROOT);
        out([`${s.branch} ${short(s.head)}: ${s.base ? `${s.ahead} commit(s) on ${short(s.base)} of` : "on"} ${s.upstream.url} ${s.upstream.branch}${s.behind ? `, ${s.behind} behind as last fetched` : ""}`,
          ...s.mods.map((m) => `  ${m.id.padEnd(14)} ${m.kind.padEnd(8)} ${m.version.padEnd(10)} ${m.source}${m.rev ? ` ${short(m.rev)}` : ""}${m.kind === "local" && m.stock ? ` (stock is ${m.stock})` : ""}${m.off ? "  [off]" : ""}`)].join("\n"), { ok: true, ...s });
        return 0;
      }
      case "refresh": {
        const steps = await refresh(ROOT, { dryRun: a.flags.has("dry-run"), base: !a.flags.has("no-base"), mods: !a.flags.has("no-mods"), manual: a.flags.has("manual"), local: a.flags.has("local"), log });
        const failed = steps.some((s) => s.result === "kept");
        out(steps.map(stepLine).join("\n"), { ok: !failed, steps });
        return failed ? 1 : 0;
      }
      case "use": {
        const [id, target] = rest, stock = a.flags.has("stock");
        if (!id || (!target && !stock) || (target && stock)) throw new Error("usage: tg dev stack use <id> <checkout>, or tg dev stack use <id> --stock\n  tg dev stack use analog ../tinkerglass-mod-analog-grade");
        return done(use(ROOT, id, stock ? null : target));
      }
      case "pick": {
        const [id, kind, x, y] = rest;
        const choice: Choice | null = kind === "release" || kind === "tree" ? { kind } : kind === "tag" && x ? { kind, ref: x } : kind === "pr" && /^\d+$/.test(x ?? "") ? { kind, number: Number(x) }
          : kind === "branch" && x && y ? { kind, url: x, ref: y } : kind === "local" && x ? { kind, path: x } : null;
        if (!id || !choice) throw new Error("usage: tg dev stack pick <id> release | tag <vX.Y.Z> | pr <n> | branch <url> <name> | local <checkout> | tree\n  tg dev stack pick analog pr 21");
        return done(pick(ROOT, id, choice));
      }
      case "off": {
        const local = readLocal(ROOT), [id] = rest;
        if (!id) throw new Error("usage: tg dev stack off <id> [--undo]");
        writeLocal(ROOT, { ...local, off: a.flags.has("undo") ? local.off.filter((x) => x !== id) : [...new Set([...local.off, id])] });
        return done(`${id}: ${a.flags.has("undo") ? "part of a try or install again" : "left out of a try or install"}`);
      }
      case "sources": {
        if (!rest[0]) throw new Error("usage: tg dev stack sources <id>\n  tg dev stack sources analog");
        const s = sources(ROOT, rest[0]);
        const model = a.flags.has("hint") ? hintSource(ROOT, rest[0], s) : undefined;
        const ab = (c: { ahead?: number; behind?: number }) => c.ahead === undefined ? "" : `  ${c.ahead} ahead, ${c.behind} behind`;
        out([`${s.id}: ${s.url}${s.main ? ` main ${short(s.main)}` : " (not reachable)"}`, `  releases: ${s.tags.slice(0, 6).map((t) => t.ref).join(" ") || "none"}`,
          ...s.locals.map((l) => `  local  ${l.name} ${l.branch ?? "(detached)"} ${short(l.rev)}${l.dirty ? " dirty" : ""}${ab(l)}`),
          ...s.branches.map((b) => `  fork   ${b.name} ${short(b.rev)}${ab(b)}`),
          ...s.prs.map((p) => `  pr     #${p.number} ${p.title} (${p.author}, checks ${p.ci})${ab(p)}`), ...(s.prsError ? [`  pull requests: ${s.prsError}`] : [])].join("\n"), { ok: true, ...s, ...(model ? { model } : {}) });
        return 0;
      }
      case "platform": {
        const p = platform(ROOT);
        out([`upstream ${short(p.upstream)}; fork ${p.fork ?? "none"}${p.onFork ? ` has ${short(p.onFork)}` : ""}`,
          ...p.branches.map((b) => `  ${b.current ? "*" : " "} ${b.branch} ${short(b.rev)}  ${b.ahead} ahead, ${b.behind} behind${b.dirty ? ", dirty" : ""}  ${b.worktree}`),
          ...p.prs.map((x) => `  pr #${x.number} ${x.title} (${x.author}, checks ${x.ci})`), ...(p.prsError ? [`  pull requests: ${p.prsError}`] : [])].join("\n"), { ok: true, ...p });
        return 0;
      }
      case "diff": case "hint": {
        const [key, ours, theirs] = rest;
        if (!key || !ours || !theirs) throw new Error(`usage: tg dev stack ${verb} <id|platform> <ours commit> <theirs commit>`);
        if (verb === "hint") { const h = hint(ROOT, key, ours, theirs); out(JSON.stringify(h), { ok: !("error" in h), ...h }); return "error" in h ? 1 : 0; }
        const d = diff(ROOT, key, ours, theirs);
        out([`${d.ahead} ahead, ${d.behind} behind; ours changes ${d.stat.files} file(s) +${d.stat.add} -${d.stat.del}; ${d.overlap.length} file(s) changed on both sides`,
          ...d.areas.map((x) => `  ${x.area}: ${x.commits}`), ...d.mine.map((c) => `  ${short(c.sha)} ${c.subject}${c.upstreamed ? "  [same patch upstream]" : ""}`)].join("\n"), { ok: true, ...d });
        return 0;
      }
      case "bump": {
        const [first, kind, value] = rest;
        if (a.flags.has("merge")) {
          const local = readLocal(ROOT);
          if (!first || !["on", "off"].includes(kind)) throw new Error("usage: tg dev stack bump --merge <id> on|off");
          writeLocal(ROOT, { ...local, merge: kind === "on" ? [...new Set([...local.merge, first])] : local.merge.filter((x) => x !== first) });
          return done(`${first}: bumped by ${kind === "on" ? "merge" : "rebase"}`);
        }
        if (!first) throw new Error("usage: tg dev stack bump platform | all | <id> local <checkout> | <id> fork <branch>");
        const r = first === "all" ? await bumpAll(ROOT, { log })
          : first === "platform" ? { steps: await refresh(ROOT, { mods: false, manual: a.flags.has("manual"), log }), bumps: [] }
          : { steps: [], bumps: [await bumpMod(ROOT, first, srcOf(kind, value), buildAlone, log)] };
        const failed = r.steps.some((s) => s.result === "kept") || r.bumps.some((b) => b.result === "kept" || b.result === "refused");
        out([...r.steps.map(stepLine), ...r.bumps.map(bumpLine)].join("\n"), { ok: !failed, ...r });
        return failed ? 1 : 0;
      }
      case "push": {
        const [first, kind, value] = rest;
        if (!first) throw new Error("usage: tg dev stack push platform | <id> local <checkout> | <id> fork <branch> --confirm=<commit>");
        const P = await import("./stack-publish.ts");
        return done(push(ROOT, first === "platform" ? "platform" : { id: first, src: srcOf(kind, value) }, flag("confirm"),
          { also: P.readPublish(ROOT).platform?.branches, as: flag("as") || undefined }));
      }
      case "bumps": { const all = journal(ROOT); out(all.map((b) => `${b.n} ${b.repo} ${b.branch} ${short(b.before)} -> ${short(b.after)}${b.pushed ? " pushed" : ""}${b.undone ? " undone" : ""}`).join("\n") || "no bumps", { ok: true, bumps: all }); return 0; }
      case "undo": {
        if (!/^\d+$/.test(rest[0] ?? "")) throw new Error("usage: tg dev stack undo <n> [--confirm=<commit>]   (tg dev stack bumps lists them)");
        return done(undo(ROOT, Number(rest[0]), flag("confirm")));
      }
      case "pack": {
        const p = await pack(ROOT, rest, log);
        out([p.core, ...p.mods.map((m) => m.zip)].join("\n"), { ok: true, ...p });
        return 0;
      }
      case "gui": {
        const { serve } = await import("./stack-gui.ts");
        const url = await serve(ROOT, { port: flag("port") ? Number(flag("port")) : 0 });
        out(url, { ok: true, url });
        if (a.flags.has("open")) spawnSync("xdg-open", [url], { stdio: "ignore" });
        return new Promise<number>(() => {});
      }
      case "apply": {
        if (!rest[0]) throw new Error("usage: tg dev stack apply <branch> [--base=<commit>] [--confirm]");
        const P = await import("./stack-publish.ts");
        const steps = P.applyBranch(ROOT, rest[0], { base: flag("base") || undefined, confirm: a.flags.has("confirm") });
        const failed = steps.find((s) => s.state === "conflict");
        out([...steps.map((s) => `  ${s.state.padEnd(8)} ${short(s.sha)} ${s.subject}${s.files?.length ? `  (${s.files.join(", ")})` : ""}`),
          failed ? `conflict at ${short(failed.sha)} ${failed.subject} in ${failed.files?.length ? failed.files.join(", ") : failed.error || "no file"}: nothing applied, the branch is where it was` : a.flags.has("confirm") ? "" : steps.some((s) => s.state === "pending") ? "plan only: --confirm applies the pending commits" : "nothing to apply"].filter(Boolean).join("\n"), { ok: !failed, steps });
        return failed ? 1 : 0;
      }
      case "scrub": {
        const S = await import("./stack-scrub.ts");
        const plan = S.scrub(ROOT, { base: flag("base") || undefined, confirm: a.flags.has("confirm") });
        out(S.scrubText(plan, a.flags.has("confirm")), { ok: !plan.unmapped.length, ...plan });
        return plan.unmapped.length ? 1 : 0;
      }
      case "sync": {
        if (!rest[0]) throw new Error("usage: tg dev stack sync <id> [--repo=<checkout>] [--to=<commit>] [--base=<commit>] [--confirm]");
        const P = await import("./stack-publish.ts");
        const s = await P.syncMod(ROOT, rest[0], { repo: flag("repo") || undefined, to: flag("to") || undefined, base: flag("base") || undefined, confirm: a.flags.has("confirm") });
        out([`${s.id}: tree ${s.version.tree} (fork ${short(s.from)}) to ${s.version.fork} (fork ${short(s.to)}); ${s.files.length} file(s); mod.json ${s.manifest}; ${s.applies ? "applies" : "DOES NOT APPLY"}`,
          ...(s.detail ? [s.detail] : []), ...s.files.map((f) => `  ${f}`), ...(s.assets ?? []).map((x) => `  rebuilt ${x.asset}${x.changed ? " (changed)" : ""}`),
          ...(s.writeBack ? [`  fork copy: ${short(s.writeBack.commit)} on ${short(s.to)}; ${s.writeBack.detail}`] : []),
          s.commit ? `committed ${short(s.commit)}` : a.flags.has("confirm") ? "nothing to commit" : "plan only: --confirm applies it and commits"].join("\n"), { ok: s.applies, ...s });
        return s.applies ? 0 : 1;
      }
      case "squash": {
        const [branch, base] = rest;
        if (!branch || !base) throw new Error("usage: tg dev stack squash <branch> <base> [--name=<branch>] [--message=<msg>] [--dry-run]");
        const P = await import("./stack-publish.ts");
        const r = P.squash(ROOT, branch, base, { name: flag("name") || undefined, message: flag("message") || undefined, dryRun: a.flags.has("dry-run"), force: a.flags.has("force") });
        out(`${r.commits} commit(s) of ${branch} on ${base} by ${r.how}: ${r.commit ? short(r.commit) : "(not made)"}, ${r.equal ? "same change" : "NOT the same change"}${r.commit && r.equal ? `, branch ${r.branch}` : ""}${r.detail ? `\n${r.detail}` : ""}`, { ok: r.equal, ...r });
        return r.equal ? 0 : 1;
      }
      case "release": {
        if (!rest[0] || !flag("zip")) throw new Error("usage: tg dev stack release <id> --zip=<mod zip> [--commit=<c>] [--repo=<checkout>] [--notes=<file>] [--confirm]");
        const P = await import("./stack-publish.ts");
        const r = P.releaseMod(ROOT, rest[0], { zip: resolve(flag("zip")), commit: flag("commit") || undefined, repo: flag("repo") || undefined,
          notes: flag("notes") ? readFileSync(flag("notes"), "utf8") : undefined, title: flag("title") || undefined, latest: !a.flags.has("not-latest"), confirm: a.flags.has("confirm") });
        out([`${r.id} ${r.tag} at ${short(r.commit)} on ${r.repo}: ${r.state}${r.detail ? ` (${r.detail})` : ""}`,
          ...(r.result ?? (r.state === "ready" ? [...r.steps.map((s) => `  ${s}`), "plan only: --confirm releases"] : []))].join("\n"), { ok: r.state !== "refused", ...r });
        return r.state === "refused" ? 1 : 0;
      }
      case "site": {
        const P = await import("./stack-publish.ts");
        const steps = P.publishSite(ROOT, { confirm: a.flags.has("confirm"), steps: rest.length ? rest : undefined, log, work: flag("work") || undefined });
        out(steps.map((s) => `${s.step}: ${s.ran ? (s.ok ? "ok" : "FAILED") : "not run"}\n    ${s.detail.replaceAll("\n", "\n    ")}`).join("\n"), { ok: steps.every((s) => s.ok), steps });
        return steps.every((s) => s.ok) ? 0 : 1;
      }
      case "merge": {
        const [id, ...branches] = rest;
        if (!id || !branches.length || !flag("name")) throw new Error("usage: tg dev stack merge <id> <branch>... --name=<new branch> [--into=<commit>] [--version=<v>] [--repo=<checkout>] [--confirm]\n  tg dev stack merge analog users/<you>/a users/<you>/b --name=users/<you>/analog-next --version=0.6.0+tg.15");
        const P = await import("./stack-publish.ts");
        const m = P.mergeMod(ROOT, id, branches, { name: flag("name"), into: flag("into") || undefined, version: flag("version") || undefined, repo: flag("repo") || undefined, confirm: a.flags.has("confirm") });
        out([m.state === "conflict" ? `conflict merging ${m.conflict!.branch} in ${m.conflict!.files.join(", ")}: nothing made` : `${branches.length} branch(es) on ${short(m.into)}${m.version ? `, version ${m.version}` : ""}: ${short(m.result!)}`,
          ...(m.contained.length ? [`  already contained: ${m.contained.join(", ")}`] : []),
          ...(m.resolved.length ? [`  conflicts resolved: ${m.resolved.join(", ")}`] : []),
          ...m.structural.map((n) => `    ${n}`),
          ...m.checks.map((c) => `  read ${c.file}: ${c.why} (${short(c.merge)})`),
          m.state === "made" ? `branch ${m.name} at ${short(m.result!)} in ${m.repo}` : m.state === "merged" ? `plan only: --confirm makes branch ${m.name}` : ""].filter(Boolean).join("\n"), { ok: m.state !== "conflict", ...m });
        return m.state === "conflict" ? 1 : 0;
      }
      case "version": {
        const [id, version] = rest;
        if (!id || !version) throw new Error("usage: tg dev stack version <id> <version> [--repo=<checkout>] [--message=<msg>] [--confirm]\n  tg dev stack version analog 0.6.0+tg.15");
        const P = await import("./stack-publish.ts");
        const v = P.setVersion(ROOT, id, version, { repo: flag("repo") || undefined, message: flag("message") || undefined, confirm: a.flags.has("confirm") });
        out([`${id} ${v.from} to ${v.to} in ${v.repo}:`, ...v.edits.map((e) => `  ${e.file}:${e.lines.join(",")}`),
          ...(v.readme ?? []).map((l) => `  README status, check its words: ${l.trim()}`),
          v.commit ? `committed ${short(v.commit)}` : "plan only: --confirm edits and commits"].join("\n"), { ok: true, ...v });
        return 0;
      }
      // a verb this tree's tg lacks may come with the branch being applied: apply runs this tree's code
      default: throw new Error(`unknown: tg dev stack ${verb} (if a branch adds it, bring that commit here by hand first: git cherry-pick or merge --ff-only; apply cannot install itself)\n${HELP}`);
    }
  }));
