// tg dev stack: keep this branch on upstream's main and its stock mods on upstream's releases.
// `refresh` rebases the branch and moves the pins in stack.json, each step only when it verifies;
// whatever fails stays where it was. Nothing is pushed, and no other checkout is written.
import { spawnSync } from "node:child_process";
import { lstatSync, mkdirSync, readFileSync, readlinkSync, rmSync, symlinkSync, unlinkSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { DEV, register, ROOT } from "./registry.ts";
import { checkout, git, modId, pristine, readStack, STACK_FILE, syncStock, writeStack, type Stack, type StockMod } from "./stock.ts";

const HELP = `tg dev stack: this branch's upstream base and stock mods (pins in ${STACK_FILE})

  tg dev stack                      the base and what the build uses for each stock mod (offline)
  tg dev stack refresh              rebase onto upstream's main, move each stock mod to upstream's
                                    newest release; every step is verified, a failed one changes nothing
      --dry-run                     only say what would change
      --no-base | --no-mods         leave the base or the mods alone
  tg dev stack use <id> <checkout>  build mod <id> from that checkout instead of stock (a symlink
                                    in mods-external; the checkout is never written)
  tg dev stack use <id> --stock     back to stock

Examples:
  ./tg dev stack refresh --dry-run
  ./tg dev stack use analog ../tinkerglass-mod-analog-grade
  ./tg dev stack --json`;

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

function sh(root: string, cmd: string): { ok: boolean; output: string } {
  const r = spawnSync(cmd, { cwd: root, shell: true, encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
  return { ok: r.status === 0, output: `${r.stdout ?? ""}${r.stderr ?? ""}` };
}

const dirty = (root: string) => git(root, "status", "--porcelain", "--untracked-files=no");

function rebase(root: string, stack: Stack, dryRun: boolean, log: (s: string) => void): Step {
  const what = `base ${stack.upstream.branch}`;
  git(root, "fetch", "-q", stack.upstream.url, stack.upstream.branch);
  const up = git(root, "rev-parse", "FETCH_HEAD"), head = git(root, "rev-parse", "HEAD");
  const from = git(root, "merge-base", head, up);
  if (from === up) return { what, result: "current", to: up };
  const news = git(root, "rev-list", "--count", `${from}..${up}`), mine = git(root, "rev-list", "--count", `${up}..${head}`);
  if (dryRun) return { what, result: "pending", from, to: up, detail: `${news} new upstream commit(s), ${mine} of ours to rebase` };
  log(`rebasing ${mine} commit(s) onto ${short(up)} (${news} new upstream)`);
  try { git(root, "rebase", "--no-update-refs", up); } catch (e) {
    const files = git(root, "diff", "--name-only", "--diff-filter=U").split("\n").filter(Boolean);
    const at = (() => { try { return git(root, "log", "-1", "--format=%h %s", "REBASE_HEAD"); } catch { return ""; } })();
    try { git(root, "rebase", "--abort"); } catch { git(root, "reset", "--hard", head); }
    return { what, result: "kept", from, to: up, detail: files.length
      ? `conflict at ${at} in ${files.join(", ")}; resolve by hand: git rebase ${short(up)}`
      : (e as Error).message };
  }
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
  return { what, result: "updated", from, to: up, detail: `${mine} commit(s) rebased, ${news} new upstream` };
}

/** Upstream's newest revision for a stock mod: the highest vX.Y.Z tag, or the tracked branch. */
export function resolveMod(mod: StockMod): { ref: string; rev: string } {
  const refs = new Map(git(".", "ls-remote", mod.url).split("\n").map((l) => l.split("\t").reverse() as [string, string]));
  if (mod.track !== "release") {
    const rev = refs.get(`refs/heads/${mod.track}`);
    if (!rev) throw new Error(`${mod.url} has no branch ${mod.track}`);
    return { ref: mod.track, rev };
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
  verifyMod?: (root: string, dir: string) => Promise<void>;
  log?: (s: string) => void;
}

export async function refresh(root: string, opts: RefreshOptions = {}): Promise<Step[]> {
  const log = opts.log ?? (() => {});
  const stack = readStack(root);
  if (!stack) throw new Error(`no ${STACK_FILE} in ${root}`);
  if (!opts.dryRun && dirty(root)) throw new Error(`the tree has uncommitted changes; commit them first:\n${dirty(root)}`);
  const steps: Step[] = [];
  if (opts.base !== false) steps.push(rebase(root, stack, !!opts.dryRun, log));
  if (opts.mods === false) return steps;
  const moved: Step[] = [];
  for (const [id, mod] of Object.entries(stack.mods)) {
    const what = `mod ${id}`;
    let to: { ref: string; rev: string };
    try { to = resolveMod(mod); } catch (e) { steps.push({ what, result: "kept", from: mod.ref, detail: (e as Error).message }); continue; }
    if (to.rev === mod.rev) { steps.push({ what, result: "current", to: mod.ref }); continue; }
    if (opts.dryRun) { steps.push({ what, result: "pending", from: mod.ref, to: to.ref }); continue; }
    const dir = join(root, "out/stack", `${id}-${short(to.rev)}`);
    try {
      log(`${id}: checking ${to.ref} (${short(to.rev)})`);
      checkout(mod.url, to.rev, dir);
      if (modId(dir) !== id) throw new Error(`it holds mod ${JSON.stringify(modId(dir))}`);
      await (opts.verifyMod ?? buildAlone)(root, dir);
    } catch (e) {
      steps.push({ what, result: "kept", from: mod.ref, to: to.ref, detail: `${to.ref} (${short(to.rev)}) does not build here:\n${tail((e as Error).message)}` });
      continue;
    } finally { rmSync(dir, { recursive: true, force: true }); }
    const step: Step = { what, result: "updated", from: mod.ref, to: to.ref, detail: `${mod.url}/compare/${short(mod.rev)}...${short(to.rev)}` };
    stack.mods[id] = { ...mod, ...to };
    steps.push(step);
    moved.push(step);
  }
  if (moved.length) {
    writeStack(root, stack);
    const ids = moved.map((s) => s.what.slice(4));
    git(root, "commit", "-q", "-m", `mods: update stock ${ids.join(", ")}`.slice(0, 72),
      "-m", moved.map((s) => `${s.what.slice(4)} ${s.from} to ${s.to}: ${s.detail}`).join("\n"), "--", STACK_FILE);
    syncStock(root, log);
  }
  return steps;
}

/** Put a symlink to `checkout` at mods-external/<id>, or (no checkout) take it away again. */
export function use(root: string, id: string, target: string | null): string {
  const stack = readStack(root);
  if (!stack?.mods[id]) throw new Error(`${id} is not a stock mod of ${STACK_FILE} (${Object.keys(stack?.mods ?? {}).join(", ")}); put other checkouts in mods-external yourself`);
  const link = join(root, "mods-external", id);
  const kind = (() => { try { return lstatSync(link).isSymbolicLink() ? "link" : "dir"; } catch { return "none"; } })();
  if (target === null) {
    if (kind === "link") unlinkSync(link);
    const state = syncStock(root).find((s) => s.id === id)!;
    if (state.state !== "stock") throw new Error(`${id} still comes from ${relative(root, state.dir)} (${state.state}); move or delete that directory to get stock`);
    return `${id}: stock ${stack.mods[id].ref}`;
  }
  const dir = resolve(target);
  if (modId(dir) !== id) throw new Error(`${target} holds ${modId(dir) ? `mod ${modId(dir)}` : "no mod.json"}, not ${id}`);
  if (dir.startsWith(join(root, "mods-external") + "/")) throw new Error(`${target} is already in mods-external and is used as it is`);
  if (kind === "link") unlinkSync(link);
  // a stock checkout nobody changed is ours to delete, anything else is someone's work
  else if (kind === "dir" && !pristine(link)) throw new Error(`${relative(root, link)} is not an unchanged stock checkout; move or delete it first`);
  else rmSync(link, { recursive: true, force: true });
  mkdirSync(dirname(link), { recursive: true });
  // relative for a sibling of this worktree (the pair can move together), absolute elsewhere
  const to = dir.startsWith(dirname(root) + "/") ? relative(dirname(link), dir) : dir;
  symlinkSync(to, link);
  return `${id}: ${relative(root, link)} -> ${to}`;
}

export function status(root: string) {
  const stack = readStack(root);
  if (!stack) throw new Error(`no ${STACK_FILE} in ${root}`);
  const states = syncStock(root, () => {});
  const mods = Object.entries(stack.mods).map(([id, mod]) => {
    const s = states.find((x) => x.id === id)!;
    const link = (() => { try { return readlinkSync(s.dir); } catch { return undefined; } })();
    return { id, stock: mod.ref, rev: mod.rev, state: s.state, dir: relative(root, s.dir), ...(link ? { link } : {}),
      version: (JSON.parse(readFileSync(join(s.dir, "mod.json"), "utf8")) as { version?: string }).version ?? "" };
  });
  // offline: upstream as the remote with stack.json's URL last saw it
  const remote = git(root, "remote").split("\n").find((r) => r && git(root, "remote", "get-url", r).replace(/\.git$/, "") === stack.upstream.url.replace(/\.git$/, ""));
  const seen = remote ? `refs/remotes/${remote}/${stack.upstream.branch}` : "";
  const base = (() => { try { return seen ? git(root, "merge-base", "HEAD", seen) : undefined; } catch { return undefined; } })();
  return { branch: git(root, "rev-parse", "--abbrev-ref", "HEAD"), head: git(root, "rev-parse", "HEAD"), upstream: stack.upstream,
    ...(base ? { base, ahead: Number(git(root, "rev-list", "--count", `${base}..HEAD`)), behind: Number(git(root, "rev-list", "--count", `${base}..${seen}`)) } : {}), mods };
}

register(`${DEV}stack`, {
  summary: "this branch's upstream base and stock mods: show them, refresh both (verified, last good kept on failure), or build a mod from a local checkout instead of stock; tg dev stack help",
  usage: "tg dev stack [refresh [--dry-run] [--no-base] [--no-mods] | use <id> <checkout> | use <id> --stock | help]",
  run: async (a, out) => {
    const [verb = "status", id, target] = a.pos;
    if (verb === "help") { out(HELP, { ok: true, help: HELP }); return 0; }
    if (verb === "status") {
      const s = status(ROOT);
      out([`${s.branch} ${short(s.head)}: ${s.base ? `${s.ahead} commit(s) on ${short(s.base)} of` : "on"} ${s.upstream.url} ${s.upstream.branch}${s.behind ? `, ${s.behind} behind as last fetched` : ""}`,
        ...s.mods.map((m) => `  ${m.id.padEnd(14)} ${m.state.padEnd(8)} ${m.state === "stock" ? `${m.stock} ${short(m.rev)}` : `${m.version} from ${m.link ?? m.dir} (stock is ${m.stock})`}`)].join("\n"), { ok: true, ...s });
      return 0;
    }
    if (verb === "use") {
      const stock = a.flags.has("stock");
      if (!id || (!target && !stock) || (target && stock)) throw new Error("usage: tg dev stack use <id> <checkout>, or tg dev stack use <id> --stock\n  ./tg dev stack use analog ../tinkerglass-mod-analog-grade");
      const message = use(ROOT, id, stock ? null : target);
      out(message, { ok: true, message });
      return 0;
    }
    if (verb !== "refresh") throw new Error(`unknown: tg dev stack ${verb}\n${HELP}`);
    const steps = await refresh(ROOT, { dryRun: a.flags.has("dry-run"), base: !a.flags.has("no-base"), mods: !a.flags.has("no-mods"), log: a.json ? undefined : (s) => out(s) });
    const failed = steps.some((s) => s.result === "kept");
    const line = (s: Step) => `${s.what}: ${{ current: `current (${s.to?.length === 40 ? short(s.to) : s.to})`, updated: `updated ${fmt(s.from)} -> ${fmt(s.to)}`,
      kept: `KEPT at ${fmt(s.from)}`, pending: `would move ${fmt(s.from)} -> ${fmt(s.to)}` }[s.result]}${s.detail ? `\n    ${s.detail.replaceAll("\n", "\n    ")}` : ""}`;
    out(steps.map(line).join("\n"), { ok: !failed, steps });
    return failed ? 1 : 0;
  },
});

const fmt = (v?: string) => (v?.length === 40 ? short(v) : v ?? "?");
