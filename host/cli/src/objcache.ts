// Object cache for tg dev build: each C source is compiled on its own (-c) and the object is kept
// under the hash of the compiler, its arguments and the source path. A cached object is reused only
// while every file the compiler read for it (its depfile) still has the same content; files under
// `fixed` (the NDK) are not hashed, the toolchain's identity (`toolchainId`) is in the key instead.
// Compiling separately and linking the objects is what the clang driver does for a multi-source
// command, so the linked output is the same.
// Not noticed: a new header placed earlier on the include path than one an object already used
// (the depfile names only files that were read). `tg dev build --no-cache` compiles everything.
import { execFile, execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readdirSync, readFileSync, realpathSync, renameSync, rmSync, statSync, utimesSync, writeFileSync } from "node:fs";
import { availableParallelism } from "node:os";
import { basename, join, resolve, sep } from "node:path";

const KEEP_MS = 3 * 24 * 3600 * 1000;

/** At most `n` callers run at once. */
export function limiter(n: number): <T>(fn: () => Promise<T>) => Promise<T> {
  let active = 0;
  const waiting: (() => void)[] = [];
  return async (fn) => {
    if (active >= n) await new Promise<void>((r) => waiting.push(r));
    active++;
    try {
      return await fn();
    } finally {
      active--;
      waiting.shift()?.();
    }
  };
}

export function exec(cmd: string, args: string[]): Promise<void> {
  return new Promise((ok, fail) => {
    execFile(cmd, args, { maxBuffer: 64 * 1024 * 1024 }, (e, stdout, stderr) => {
      if (e) fail(new Error(`${basename(cmd)} failed:\n${stderr}${stdout}`));
      else ok();
    });
  });
}

/** The prerequisites of a make-style depfile (`obj: a.c b.h \` with `\ ` for spaces). */
export function parseDepfile(text: string): string[] {
  const body = text.replace(/\\\r?\n/g, " ");
  const colon = body.search(/:(\s|$)/);
  const deps: string[] = [];
  let cur = "";
  const rest = colon < 0 ? "" : body.slice(colon + 1);
  for (let i = 0; i < rest.length; i++) {
    const c = rest[i];
    if (c === "\\" && rest[i + 1] === " ") { cur += " "; i++; continue; }
    if (/\s/.test(c)) { if (cur) deps.push(cur); cur = ""; continue; }
    cur += c;
  }
  if (cur) deps.push(cur);
  return deps;
}

/** What identifies a compiler beyond its path: where the path really leads, that file's size and
 *  time, what it says its version is, and `files` (the NDK's source.properties, say) when present.
 *  An NDK replaced in place under the same path gets other objects. */
export function toolchainId(cc: string, files: string[] = []): string {
  const real = realpathSync(cc);
  const st = statSync(real);
  const version = execFileSync(cc, ["--version"], { encoding: "utf8" });
  const extra = files.map((f) => (existsSync(f) ? readFileSync(f, "utf8") : ""));
  return createHash("sha256").update(JSON.stringify([real, st.size, st.mtimeMs, version, extra])).digest("hex");
}

export interface ObjCacheOptions {
  cc: string;
  /** Anything else the objects depend on that is not in the arguments (`toolchainId`, say). */
  salt?: string;
  /** Directory whose files are trusted not to change (not hashed). */
  fixed?: string;
  jobs?: number;
  /** false: compile everything, read and record nothing (release builds) */
  reuse?: boolean;
}

export class ObjCache {
  readonly run: <T>(fn: () => Promise<T>) => Promise<T>;
  readonly stats = { hits: 0, misses: 0 };
  private readonly hashes = new Map<string, { mtimeMs: number; size: number; hash: string }>();
  private readonly pending = new Map<string, Promise<string>>();
  private readonly used = new Set<string>();

  readonly dir: string;
  private readonly opts: ObjCacheOptions;

  constructor(dir: string, opts: ObjCacheOptions) {
    this.dir = dir;
    this.opts = opts;
    mkdirSync(dir, { recursive: true });
    this.run = limiter(opts.jobs ?? availableParallelism());
  }

  /** A file's content hash, null when unreadable. A hash taken earlier in this build is used only
   *  while the file's time and size are the same: a header edited between two compiles is read again. */
  private hashFile(p: string): string | null {
    try {
      const { mtimeMs, size } = statSync(p);
      const had = this.hashes.get(p);
      if (had && had.mtimeMs === mtimeMs && had.size === size) return had.hash;
      const hash = createHash("sha256").update(readFileSync(p)).digest("hex");
      this.hashes.set(p, { mtimeMs, size, hash });
      return hash;
    } catch {
      return null;
    }
  }

  private fresh(depsFile: string): boolean {
    let deps: Record<string, string>;
    try {
      deps = JSON.parse(readFileSync(depsFile, "utf8")) as Record<string, string>;
    } catch {
      return false;
    }
    return Object.entries(deps).every(([p, h]) => this.hashFile(p) === h);
  }

  /** The object file for `src` compiled with `args` (which must not contain -c, -o or -M*). */
  object(src: string, args: string[]): Promise<string> {
    const abs = resolve(src);
    const key = createHash("sha256").update(JSON.stringify([this.opts.salt ?? "", this.opts.cc, args, abs])).digest("hex").slice(0, 32);
    let p = this.pending.get(key);
    if (!p) {
      p = this.build(key, abs, args);
      this.pending.set(key, p);
    }
    return p;
  }

  private async build(key: string, src: string, args: string[]): Promise<string> {
    const reuse = this.opts.reuse !== false;
    const obj = join(this.dir, reuse ? `${key}.o` : `${key}.fresh.o`);
    const depsFile = join(this.dir, `${key}.deps`);
    this.used.add(key);
    if (reuse && existsSync(obj) && this.fresh(depsFile)) {
      this.stats.hits++;
      const now = new Date();
      try { utimesSync(obj, now, now); utimesSync(depsFile, now, now); } catch { /* best effort, only for pruning */ }
      return obj;
    }
    this.stats.misses++;
    const tmp = join(this.dir, `${key}.${process.pid}.tmp`);
    if (reuse) rmSync(depsFile, { force: true });
    try {
      const start = Date.now();
      await this.run(() => exec(this.opts.cc, [...args, "-c", src, "-o", `${tmp}.o`, "-MD", "-MF", `${tmp}.d`]));
      const deps: Record<string, string> = {};
      let racing = false;
      const fixed = this.opts.fixed ? resolve(this.opts.fixed) + sep : undefined;
      for (const d of parseDepfile(readFileSync(`${tmp}.d`, "utf8"))) {
        const p = resolve(d);
        if (fixed && p.startsWith(fixed)) continue;
        const h = this.hashFile(p);
        if (h === null) throw new Error(`${d}: listed by the compiler for ${src} but unreadable`);
        deps[p] = h;
        if (Math.floor(statSync(p).mtimeMs) > start) racing = true;
      }
      renameSync(`${tmp}.o`, obj);
      // an input edited while it compiled may not match its hash: use the object once, never again
      if (!racing && reuse) writeFileSync(depsFile, JSON.stringify(deps));
    } finally {
      rmSync(`${tmp}.o`, { force: true });
      rmSync(`${tmp}.d`, { force: true });
    }
    return obj;
  }

  /** Remove entries this build did not use that were last used more than three days ago. */
  prune(now = Date.now()): void {
    for (const f of readdirSync(this.dir)) {
      const key = f.replace(/\..*$/, "");
      if (this.used.has(key)) continue;
      const p = join(this.dir, f);
      try {
        if (now - statSync(p).mtimeMs > KEEP_MS) rmSync(p, { force: true });
      } catch { /* raced with another build */ }
    }
  }
}
