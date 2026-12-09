import { createHash, randomBytes } from "node:crypto";
import { mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { open, type FileHandle } from "node:fs/promises";
import { join } from "node:path";
import { DatabaseSync } from "node:sqlite";
import { rcompare, valid } from "semver";

export interface ModRow {
  key: string; host: string; url: string;
  first_seen: string; last_seen: string; downloads: number; stars: number | null; latest: string | null;
}
export interface ReleaseRow {
  mod: string; tag: string; release_id: number; asset_id: number; sha256: string; size: number;
  manifest: string; first_seen: string; downloads: number;
}
export interface CheckRow { checked_at: string; error: string | null; }

const sha256 = (bytes: Uint8Array) => createHash("sha256").update(bytes).digest("hex");
const HEX = /^[0-9a-f]{64}$/;

export class Store {
  readonly db: DatabaseSync;
  readonly dir: string;
  private readonly verifiedBlobs = new Map<string, string>();
  constructor(dir: string) {
    this.dir = dir;
    mkdirSync(join(dir, "sha256"), { recursive: true });
    mkdirSync(join(dir, "bundles"), { recursive: true });
    this.db = new DatabaseSync(join(dir, "db.sqlite"));
    this.db.exec(`
      PRAGMA journal_mode = WAL;
      PRAGMA busy_timeout = 5000;
      CREATE TABLE IF NOT EXISTS mods (
        key TEXT PRIMARY KEY, host TEXT NOT NULL, url TEXT NOT NULL,
        first_seen TEXT NOT NULL, last_seen TEXT NOT NULL, downloads INTEGER NOT NULL DEFAULT 0,
        stars INTEGER, latest TEXT);
      CREATE TABLE IF NOT EXISTS releases (
        mod TEXT NOT NULL, tag TEXT NOT NULL, release_id INTEGER NOT NULL, asset_id INTEGER NOT NULL,
        sha256 TEXT NOT NULL, size INTEGER NOT NULL, manifest TEXT NOT NULL, first_seen TEXT NOT NULL,
        downloads INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (mod, tag));
      CREATE INDEX IF NOT EXISTS releases_sha ON releases (sha256);
      CREATE TABLE IF NOT EXISTS bundles (digest TEXT NOT NULL, id TEXT NOT NULL, PRIMARY KEY (digest, id));
      CREATE TABLE IF NOT EXISTS checks (digest TEXT PRIMARY KEY, checked_at TEXT NOT NULL, error TEXT);
    `);
    if (!(this.db.prepare("PRAGMA table_info(bundles)").all() as unknown as { name: string }[]).some((c) => c.name === "github_id"))
      this.db.exec("ALTER TABLE bundles ADD COLUMN github_id INTEGER");
  }

  close() { this.db.close(); }

  mods(): ModRow[] { return this.db.prepare("SELECT * FROM mods").all() as unknown as ModRow[]; }
  mod(key: string): ModRow | undefined {
    return this.db.prepare("SELECT * FROM mods WHERE key = ?").get(key) as unknown as ModRow | undefined;
  }
  releases(key: string): ReleaseRow[] {
    const rows = this.db.prepare("SELECT * FROM releases WHERE mod = ?").all(key) as unknown as ReleaseRow[];
    const v = (tag: string) => valid(tag.replace(/^v/, "")) ?? "0.0.0";
    return rows.sort((a, b) => rcompare(v(a.tag), v(b.tag)) || (a.first_seen < b.first_seen ? 1 : -1));
  }
  release(key: string, tag: string): ReleaseRow | undefined {
    return this.db.prepare("SELECT * FROM releases WHERE mod = ? AND tag = ?").get(key, tag) as unknown as ReleaseRow | undefined;
  }
  releasesByDigest(digest: string, host: string): (ReleaseRow & { url: string })[] {
    return this.db.prepare("SELECT r.*, m.url AS url FROM releases r JOIN mods m ON m.key = r.mod WHERE r.sha256 = ? AND m.host = ?")
      .all(digest, host) as unknown as (ReleaseRow & { url: string })[];
  }

  touchMod(m: { key: string; host: string; url: string }, now: string, latest?: string) {
    this.db.prepare(`INSERT INTO mods (key, host, url, first_seen, last_seen, latest) VALUES (?, ?, ?, ?, ?, ?)
      ON CONFLICT(key) DO UPDATE SET last_seen = excluded.last_seen,
        latest = COALESCE(excluded.latest, mods.latest)`)
      .run(m.key, m.host, m.url, now, now, latest ?? null);
  }
  addRelease(r: Omit<ReleaseRow, "downloads">) {
    return this.db.prepare(`INSERT INTO releases (mod, tag, release_id, asset_id, sha256, size, manifest, first_seen)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(mod, tag) DO NOTHING`)
      .run(r.mod, r.tag, r.release_id, r.asset_id, r.sha256, r.size, r.manifest, r.first_seen).changes > 0;
  }
  addModRelease(m: { key: string; host: string; url: string }, now: string, r: Omit<ReleaseRow, "downloads">) {
    this.db.exec("BEGIN");
    try {
      this.touchMod(m, now);
      const added = this.addRelease(r);
      this.db.exec("COMMIT");
      return added;
    } catch (error) { this.db.exec("ROLLBACK"); throw error; }
  }
  setStars(key: string, stars: number) { this.db.prepare("UPDATE mods SET stars = ? WHERE key = ?").run(stars, key); }
  setLatest(key: string, tag: string, now: string) {
    this.db.prepare("UPDATE mods SET latest = ?, last_seen = ? WHERE key = ?").run(tag, now, key);
  }
  countDownload(key: string, tag: string, now: string) {
    this.db.prepare("UPDATE mods SET downloads = downloads + 1, last_seen = ? WHERE key = ?").run(now, key);
    this.db.prepare("UPDATE releases SET downloads = downloads + 1 WHERE mod = ? AND tag = ?").run(key, tag);
  }

  bundleGithubId(digest: string, id: string): number | null {
    const row = this.db.prepare("SELECT github_id FROM bundles WHERE digest = ? AND id = ?").get(digest, id) as unknown as { github_id: number | null } | undefined;
    return row?.github_id ?? null;
  }
  /** Remember GitHub's attestation id for bundles stored before it was known. */
  setGithubId(digest: string, id: string, githubId: number) {
    this.db.prepare("UPDATE bundles SET github_id = ? WHERE digest = ? AND id = ? AND github_id IS NULL").run(githubId, digest, id);
  }
  bundleIds(digest: string): string[] {
    return (this.db.prepare("SELECT id FROM bundles WHERE digest = ? ORDER BY id").all(digest) as unknown as { id: string }[]).map((r) => r.id);
  }
  bundleCount(digest: string): number {
    return (this.db.prepare("SELECT COUNT(*) AS n FROM bundles WHERE digest = ?").get(digest) as unknown as { n: number }).n;
  }
  addBundles(digest: string, items: { id: string; text: string }[]) {
    for (const { id, text } of items) this.writeAtomic(join(this.dir, "bundles", id), text);
    this.db.exec("BEGIN");
    try {
      for (const { id } of items) this.db.prepare("INSERT OR IGNORE INTO bundles (digest, id) VALUES (?, ?)").run(digest, id);
      this.db.exec("COMMIT");
    } catch (error) { this.db.exec("ROLLBACK"); throw error; }
  }
  readBundle(id: string): unknown {
    try { return JSON.parse(readFileSync(join(this.dir, "bundles", id), "utf8")); } catch { return undefined; }
  }
  check(digest: string): CheckRow | undefined {
    return this.db.prepare("SELECT checked_at, error FROM checks WHERE digest = ?").get(digest) as unknown as CheckRow | undefined;
  }
  setCheck(digest: string, at: string, error: string | null) {
    this.db.prepare(`INSERT INTO checks (digest, checked_at, error) VALUES (?, ?, ?)
      ON CONFLICT(digest) DO UPDATE SET checked_at = excluded.checked_at, error = excluded.error`).run(digest, at, error);
  }

  private writeAtomic(path: string, data: string | Uint8Array) {
    const tmp = `${path}.${process.pid}.${randomBytes(6).toString("hex")}.tmp`;
    try { writeFileSync(tmp, data); renameSync(tmp, path); }
    catch (error) { rmSync(tmp, { force: true }); throw error; }
  }
  writeBlob(digest: string, bytes: Uint8Array) {
    if (!HEX.test(digest)) throw new Error("invalid digest");
    this.verifiedBlobs.delete(digest);
    this.writeAtomic(join(this.dir, "sha256", digest), bytes);
  }
  /** Caller owns the verified descriptor; unchanged immutable blobs need no re-hash. */
  async openBlob(digest: string): Promise<FileHandle | undefined> {
    if (!HEX.test(digest)) throw new Error("invalid digest");
    let file: FileHandle;
    try { file = await open(join(this.dir, "sha256", digest), "r"); }
    catch (error) {
      if (error instanceof Error && "code" in error && error.code === "ENOENT") {
        this.verifiedBlobs.delete(digest);
        return undefined;
      }
      throw error;
    }
    let verified = false;
    try {
      const stamp = async () => {
        const s = await file.stat({ bigint: true });
        return `${s.dev}:${s.ino}:${s.size}:${s.mtimeNs}:${s.ctimeNs}`;
      };
      const before = await stamp();
      if (this.verifiedBlobs.get(digest) !== before) {
        this.verifiedBlobs.delete(digest);
        const hash = createHash("sha256");
        for await (const chunk of file.createReadStream({ autoClose: false }))
          hash.update(chunk);
        if (hash.digest("hex") !== digest || await stamp() !== before) return undefined;
        this.verifiedBlobs.set(digest, before);
      }
      verified = true;
      return file;
    } finally { if (!verified) await file.close(); }
  }
}

export { sha256 };
