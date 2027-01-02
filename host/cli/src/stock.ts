// Stock mods: upstream's standalone mod repositories at the revisions stack.json pins, checked out
// into mods/<id> so the build's own local-checkout rule takes them.
// stack.local.json (untracked) puts this machine's picks over those pins: another tag, a fork
// branch or a pull request, pinned by commit the same way. Any other checkout of the same mod id in
// mods (a symlink to a sibling worktree, a clone) wins over both and is never touched.
// Updating the pins is `tg dev stack refresh` (stack.ts).
import { execFileSync } from "node:child_process";
import { existsSync, lstatSync, mkdirSync, readdirSync, readFileSync, readlinkSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { basename, dirname, join, relative, resolve } from "node:path";

export const STACK_FILE = "stack.json";
export const LOCAL_FILE = "stack.local.json";
/** In a stock checkout's .git: the revision we checked out. Its absence means the checkout is not ours. */
const MARKER = "tinkerglass-stock";

export interface StockMod {
  url: string;
  /** "release": the highest vX.Y.Z tag. "tag": stays at `ref`. "pr:<n>": that pull request's head. Anything else: that branch */
  track: string;
  /** the tag or branch `rev` was resolved from */
  ref: string;
  rev: string;
  /** a script of the mod's that makes assets it does not commit; run with node in each new checkout */
  make?: string;
}
export interface Stack {
  upstream: { url: string; branch: string };
  /** the owner's fork of the platform: the only owner anything is ever pushed to */
  fork?: string;
  /** shell commands, run in the tree after a rebase; all must pass */
  verify: string[];
  mods: Record<string, StockMod>;
  /** other people's releases the site offers beside the pins, as they were released (tools/site/market.ts) */
  site?: { also?: Record<string, Pick<StockMod, "url" | "ref">> };
}
/** This machine's choices, never committed. */
export interface Local {
  /** picks over stack.json's pins, and pins for mods it does not name */
  mods: Record<string, StockMod>;
  /** mods left out of a try or an install */
  off: string[];
  /** mods whose branches are bumped by a merge instead of a rebase */
  merge: string[];
}
export interface StockState {
  id: string;
  /** stock: our checkout at the pin. local: another checkout of this id is used. modified: our checkout, changed by hand, left alone. */
  state: "stock" | "local" | "modified";
  /** the checkout the build uses */
  dir: string;
}

export function git(cwd: string, ...args: string[]): string {
  try {
    return execFileSync("git", ["-C", cwd, ...args], { stdio: ["ignore", "pipe", "pipe"], encoding: "utf8", env: { ...process.env, GIT_EDITOR: "true" } }).trim();
  } catch (e) {
    const err = e as { stderr?: string; stdout?: string };
    throw new Error(`git ${args.join(" ")}: ${(err.stderr || err.stdout || String(e)).trim()}`);
  }
}

export function readStack(root: string): Stack | null {
  const file = join(root, STACK_FILE);
  return existsSync(file) ? JSON.parse(readFileSync(file, "utf8")) as Stack : null;
}

export function writeStack(root: string, stack: Stack): void {
  writeFileSync(join(root, STACK_FILE), JSON.stringify(stack, null, 2) + "\n");
}

export function readLocal(root: string): Local {
  const file = join(root, LOCAL_FILE);
  const l = existsSync(file) ? JSON.parse(readFileSync(file, "utf8")) as Partial<Local> : {};
  return { mods: l.mods ?? {}, off: l.off ?? [], merge: l.merge ?? [] };
}

export function writeLocal(root: string, local: Local): void {
  writeFileSync(join(root, LOCAL_FILE), JSON.stringify(local, null, 2) + "\n");
}

/** What the build checks out: stack.json's pins with this machine's picks over them. */
export function pins(root: string): Record<string, StockMod> {
  return { ...(readStack(root)?.mods ?? {}), ...readLocal(root).mods };
}

export function modId(dir: string): string | null {
  try { return (JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { id?: string }).id ?? null; } catch { return null; }
}

/** The npm packages a mod's panel is built with, as the mod workflows install them: no scripts of theirs run. */
function installPackages(dir: string): void {
  const { packageManager } = JSON.parse(readFileSync(new URL("../../../package.json", import.meta.url), "utf8")) as { packageManager: string };
  const args = ["-y", packageManager, "install", "--frozen-lockfile", "--ignore-scripts", "--ignore-pnpmfile", "--ignore-workspace"];
  try { execFileSync("npx", args, { cwd: dir, stdio: ["ignore", "pipe", "pipe"], encoding: "utf8", shell: process.platform === "win32" }); } catch (e) {
    const err = e as { stderr?: string; stdout?: string };
    throw new Error(`its npm packages do not install: ${(err.stderr || err.stdout || String(e)).trim()}`);
  }
}

/** Check out exactly `rev` of `url` into `dest`, which appears complete or not at all. */
export function checkout(url: string, rev: string, dest: string, make?: string): void {
  // one level below a sibling of dest: the build looks for mod.json in immediate children only
  const tmp = join(dirname(dest), `.tmp-${process.pid}`, basename(dest));
  rmSync(dirname(tmp), { recursive: true, force: true });
  mkdirSync(tmp, { recursive: true });
  try {
    git(tmp, "-c", "init.defaultBranch=main", "init", "-q");
    git(tmp, "remote", "add", "origin", url);
    git(tmp, "fetch", "-q", "--depth", "1", "origin", rev);
    git(tmp, "-c", "advice.detachedHead=false", "checkout", "-q", "--detach", "FETCH_HEAD");
    if (git(tmp, "rev-parse", "HEAD") !== rev) throw new Error(`fetched ${git(tmp, "rev-parse", "HEAD")}`);
    if (existsSync(join(tmp, "pnpm-lock.yaml"))) installPackages(tmp);
    if (make) execFileSync(process.execPath, [make], { cwd: tmp, stdio: ["ignore", "ignore", "pipe"] });
    writeFileSync(join(tmp, ".git", MARKER), rev + "\n");
    rmSync(dest, { recursive: true, force: true });
    renameSync(tmp, dest);
  } catch (e) {
    throw new Error(`cannot check out ${rev} of ${url}: ${e instanceof Error ? e.message : e}`);
  } finally { rmSync(dirname(tmp), { recursive: true, force: true }); }
}

/** stack.publish.json's checkout of mod `id` (untracked, this machine's), when it names one. */
function publishedCheckout(root: string, id: string): string | null {
  try {
    const p = (JSON.parse(readFileSync(join(root, "stack.publish.json"), "utf8")) as { tracks?: Record<string, { repo?: string }> }).tracks?.[id]?.repo;
    return p ? resolve(dirname(root), p.startsWith("../") ? p.slice(3) : p) : null;
  } catch { return null; }
}

function tryCheckout(repo: string, rev: string, dest: string, make?: string): boolean {
  try { checkout(repo, rev, dest, make); return true; } catch { return false; }
}

const isLink = (p: string) => { try { return lstatSync(p).isSymbolicLink(); } catch { return false; } };
/** A checkout this module made (its marker is in .git), whatever happened to it since. */
const isOurs = (dir: string) => !isLink(dir) && existsSync(join(dir, ".git", MARKER));

/** The revision of a checkout we made that nobody changed since, else null. The contract header does not
 *  count: a build regenerates it, and a mod may have committed one from another generator. */
export function pristine(dir: string): string | null {
  if (!isOurs(dir)) return null;
  const rev = readFileSync(join(dir, ".git", MARKER), "utf8").trim();
  try { return git(dir, "rev-parse", "HEAD") === rev && !git(dir, "status", "--porcelain", "--", ".", ":(exclude,glob)gen/tg_*_contract.h") ? rev : null; } catch { return null; }
}

const said = new Set<string>();
const word = (mod: StockMod) => mod.track === "release" ? "stock" : "pinned";

/** Bring mods in line with the pins: fetch what is missing or behind, step aside for local
 *  checkouts. Needs the network only when a pin is not checked out yet. */
export function syncStock(root: string, log: (s: string) => void = (s) => process.stderr.write(s + "\n")): StockState[] {
  const stack = readStack(root);
  if (!stack) return [];
  const say = (s: string) => { if (!said.has(root + s)) { said.add(root + s); log(s); } };
  const ext = join(root, "mods");
  if (existsSync(join(ext, "mod.json"))) {
    say("mods is itself a mod checkout: the stock mods of stack.json are not used");
    return [];
  }
  mkdirSync(ext, { recursive: true });
  const provided = new Map<string, string[]>();
  for (const e of readdirSync(ext, { withFileTypes: true })) {
    const dir = join(ext, e.name), id = (e.isDirectory() || e.isSymbolicLink()) && modId(dir);
    if (id) provided.set(id, [...(provided.get(id) ?? []), dir]);
  }
  const wanted = pins(root);
  // a checkout of ours whose pin is gone
  for (const [id, dirs] of provided) for (const dir of dirs) {
    if (wanted[id] || !isOurs(dir)) continue;
    if (pristine(dir)) rmSync(dir, { recursive: true, force: true });
    else say(`${id}: ${relative(root, dir)} has no pin any more but was changed by hand; it is still built.`);
  }
  const out: StockState[] = [];
  for (const [id, mod] of Object.entries(wanted)) {
    const own = join(ext, id), rel = (d: string) => relative(root, d);
    const ours = isOurs(own);
    const others = (provided.get(id) ?? []).filter((d) => d !== own || !ours);
    if (others.length) {
      if (ours) {
        if (pristine(own)) rmSync(own, { recursive: true, force: true });
        else say(`${id}: both ${rel(own)} (stock, changed by hand) and ${rel(others[0])} provide it; remove one`);
      }
      say(`${id}: local checkout ${rel(others[0])} is used, not ${word(mod)} ${mod.ref}${isLink(others[0]) ? `; a symlink of your own: tg dev stack pick ${id} local <dir> sets it up the way the stack tools expect` : ""}`);
      out.push({ id, state: "local", dir: others[0] });
    } else if (ours && !pristine(own)) {
      say(`${id}: ${rel(own)} was changed by hand and is left alone (${word(mod)} is ${mod.ref}; delete the directory to get it back)`);
      out.push({ id, state: "modified", dir: own });
    } else {
      if (!ours && (existsSync(own) || isLink(own)))
        throw new Error(`${rel(own)}${isLink(own) ? ` (a symlink to ${readlinkSync(own)}, ${existsSync(own) ? "without a mod.json for it" : "dangling"})` : ""} is in the way of stock ${id}: it holds no checkout of that mod. `
          + `Move it away, or point it at one: tg dev stack pick ${id} local <dir>`);
      if (pristine(own) !== mod.rev) {
        try { checkout(mod.url, mod.rev, own, mod.make); } catch (e) {
          // a pin `refresh --local` moved to a commit only the mod's checkout has yet: the mod is pushed before the platform
          const repo = publishedCheckout(root, id);
          if (repo && tryCheckout(repo, mod.rev, own, mod.make)) {
            log(`${id}: ${mod.rev.slice(0, 8)} is not on ${mod.url} yet: checked out from ${repo}; push it before the platform`);
            out.push({ id, state: "stock", dir: own });
            continue;
          }
          throw new Error(`${word(mod)} ${id} ${mod.ref}: ${e instanceof Error ? e.message : e}. The pin is in ${STACK_FILE}; tg dev stack shows the state`);
        }
        if (modId(own) !== id) throw new Error(`stock ${id}: ${mod.url} at ${mod.rev} holds mod ${JSON.stringify(modId(own))}`);
        log(`${id}: ${word(mod)} ${mod.ref} (${mod.rev.slice(0, 8)}) checked out in ${rel(own)}`);
      }
      out.push({ id, state: "stock", dir: own });
    }
  }
  return out;
}
