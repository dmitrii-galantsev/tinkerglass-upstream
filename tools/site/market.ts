// The site's own marketplace, as files the web server hands out under the mod proxy's routes (host/core/src/mod/proxy.ts;
// nginx.conf beside this has the rules). A release pin and stack.json's site.also are upstream's own archives with their
// attestations; a branch pin is packed from its checkout, and its digest goes into the build, which vouches for it.
// Usage: tsx tools/site/market.ts <out dir>    writes mods/<id>.zip, market/ and own.json (the digests of our builds)
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { packMod } from "../../host/cli/src/build.ts";
import { buildPanel } from "../../host/cli/src/panel-build.ts";
import { git, pins, readStack, syncStock } from "../../host/cli/src/stock.ts";
import { sha256Hex } from "../../host/core/src/bundle.ts";
import { fetchProxiedAttestations, listKnownMods } from "../../host/core/src/mod/proxy.ts";
import { readModRelease } from "../../host/core/src/mod/release.ts";
import { modSource } from "../../host/core/src/mod/source.ts";
import { summarizeBundle, type AttestationSummary } from "../../host/core/src/mod/trust.ts";

const UPSTREAM = "https://api.tinkerglass.org", PLATFORM = "zv902";

export interface Entry {
  url: string;
  tag: string;
  archive: Uint8Array;
  releaseId: number;
  assetId: number;
  attestations: { bundle: unknown; githubId?: number }[];
}

/** The files of the routes, by path under market/: a route is a folder with index.json in it, a picture is a file. */
export async function marketFiles(entries: Entry[]): Promise<Map<string, Uint8Array>> {
  const files = new Map<string, Uint8Array>();
  const json = (path: string, value: unknown) => files.set(`${path}/index.json`, new TextEncoder().encode(JSON.stringify(value)));
  const repos = [];
  for (const entry of entries) {
    const source = modSource(entry.url), sha256 = await sha256Hex(entry.archive);
    const { meta: { manifest }, images } = await readModRelease(entry.archive, entry.tag);
    const summaries: AttestationSummary[] = [];
    for (const { bundle } of entry.attestations) summaries.push(await summarizeBundle(bundle, sha256));
    const mods = { [manifest.id]: [{ assetId: entry.assetId, sha256, size: entry.archive.byteLength, manifest, attestations: summaries }] };
    const repo = { url: source.url, stars: null, releases: [{ tag: entry.tag, releaseId: entry.releaseId, mods }] };
    repos.push(repo);
    const at = `repos/github.com/${source.owner}/${source.repo}`, release = `${at}/-/releases/${entry.tag}`;
    const variant = `${release}/mods/${manifest.id}/variants/${sha256}`;
    json(at, repo);
    json(`${release}/mods`, { mods });
    json(`${variant}/attestations`, {
      bundles: entry.attestations.map((a) => a.bundle), githubIds: entry.attestations.map((a) => a.githubId ?? null), next: null,
    });
    for (const [i, path] of (manifest.images ?? []).entries()) {
      const picture = images.get(path);
      if (!picture) throw new Error(`${manifest.id}: no ${path} in its archive`);
      files.set(`${variant}/images/${i}`, picture);
    }
  }
  json("repos", { repos });
  return files;
}

async function released(id: string, url: string, tag: string, cache: string): Promise<Entry> {
  const source = modSource(url);
  const mod = (await listKnownMods(UPSTREAM, true, source)).find((m) => m.id === id && m.tag === tag && PLATFORM in m.manifest.platforms);
  if (!mod) throw new Error(`${id}: upstream's marketplace has no ${tag} for ${PLATFORM}`);
  const listing = await (await fetch(`${UPSTREAM}/repos/github.com/${source.owner}/${source.repo}`)).json() as
    { releases: { tag: string; releaseId: number; mods: Record<string, { sha256: string; assetId: number }[]> }[] };
  const release = listing.releases.find((r) => r.tag === tag)!, { assetId } = release.mods[id].find((v) => v.sha256 === mod.sha256)!;
  const kept = join(cache, `${mod.sha256}.zip`);
  if (!existsSync(kept)) {
    // from GitHub, so that upstream's download count stays theirs
    const response = await fetch(`https://api.github.com/repos/${source.owner}/${source.repo}/releases/assets/${assetId}`, { headers: { accept: "application/octet-stream" } });
    if (!response.ok) throw new Error(`${id}: GitHub answered ${response.status} for its archive`);
    mkdirSync(cache, { recursive: true });
    writeFileSync(kept, new Uint8Array(await response.arrayBuffer()));
  }
  const archive = new Uint8Array(readFileSync(kept));
  if (await sha256Hex(archive) !== mod.sha256) throw new Error(`${id}: GitHub's archive is not the one upstream's marketplace lists (${kept})`);
  const attestations = await fetchProxiedAttestations(UPSTREAM, source, tag, id, mod.sha256);
  return { url: source.url, tag, archive, releaseId: release.releaseId, assetId, attestations };
}

async function ours(root: string, id: string, dir: string, url: string, rev: string): Promise<Entry> {
  if (git(dir, "rev-parse", "HEAD") !== rev) throw new Error(`${id}: ${dir} is not at ${rev}, the pin`);
  const dirty = git(dir, "status", "--porcelain", "--untracked-files=no");
  if (dirty) throw new Error(`${id}: ${dir} has changes:\n${dirty}`);
  const manifest = JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { version: string; web?: { panel?: string } };
  const packed = await packMod(root, dir, manifest.web?.panel ? await buildPanel(root, dir) : undefined, undefined, PLATFORM);
  // GitHub's numbers of a release, which there is none of yet; a host takes them as hints only
  return { url, tag: `v${manifest.version}`, archive: new Uint8Array(readFileSync(join(root, packed.zips[0]))), releaseId: 1, assetId: 1, attestations: [] };
}

async function main(out: string) {
  const root = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
  const stack = readStack(root);
  if (!stack) throw new Error("no stack.json");
  const dirs = new Map(syncStock(root).map((s) => [s.id, s.dir]));
  const entries: [string, Entry][] = [], own: string[] = [], cache = join(dirname(out), "archives");
  for (const [id, pin] of Object.entries(pins(root))) {
    if (pin.track === "release") { entries.push([id, await released(id, pin.url, pin.ref, cache)]); continue; }
    const entry = await ours(root, id, dirs.get(id)!, pin.url, pin.rev);
    entries.push([id, entry]);
    own.push(await sha256Hex(entry.archive));
  }
  for (const [id, also] of Object.entries(stack.site?.also ?? {})) entries.push([id, await released(id, also.url, also.ref, cache)]);
  for (const dir of ["mods", "market"]) { rmSync(join(out, dir), { recursive: true, force: true }); mkdirSync(join(out, dir), { recursive: true }); }
  for (const [id, entry] of entries) writeFileSync(join(out, "mods", `${id}.zip`), entry.archive);
  for (const [path, data] of await marketFiles(entries.map(([, e]) => e))) {
    mkdirSync(dirname(join(out, "market", path)), { recursive: true });
    writeFileSync(join(out, "market", path), data);
  }
  writeFileSync(join(out, "own.json"), JSON.stringify(own));
  for (const [id, entry] of entries) console.log(id, entry.tag, entry.url, await sha256Hex(entry.archive));
}

if (process.argv[1] === fileURLToPath(import.meta.url)) await main(resolve(process.argv[2]));
