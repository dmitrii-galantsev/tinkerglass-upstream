// One release archive per mod of a field bundle, byte for byte what the app installs from it.
// Usage: tsx tools/site/make-mods.ts <field bundle zip> <out dir>
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { unzipSync } from "fflate";
import { sha256Hex } from "../../host/core/src/bundle.ts";
import { device } from "../../host/core/src/contract.ts";
import { writeModRelease } from "../../host/core/src/mod/release.ts";

const [bundlePath, outDir] = process.argv.slice(2);
const raw = unzipSync(new Uint8Array(readFileSync(bundlePath)));
const meta = JSON.parse(new TextDecoder().decode(raw["bundle.json"]));
mkdirSync(outDir, { recursive: true });
let bad = 0;
for (const m of meta.mods) {
  const id: string = m.manifest.id;
  const rj = raw[`files/mods/${id}/release.json`];
  if (id.startsWith("core") || !rj) continue;
  const mod = JSON.parse(new TextDecoder().decode(rj)).mod;
  const files = new Map<string, Uint8Array>(mod.files.map((f: { path: string }) => [f.path, raw[`files/${f.path}`]]));
  const panel = new Map<string, Uint8Array>((mod.panel?.files ?? []).map((f: { path: string }) => [f.path, raw[`files/mods/${id}/panel/${f.path}`]]));
  const images = new Map<string, Uint8Array>((mod.manifest.images ?? []).map((p: string) => [p, raw[`files/mods/${id}/${device.files.mod_images}/${p}`]]));
  const zip = writeModRelease(mod, files, panel, images);
  const hash = await sha256Hex(zip);
  const want = JSON.parse(new TextDecoder().decode(rj)).sha256;
  if (hash !== want) bad++;
  console.log(id, hash, hash === want ? "ok" : `MISMATCH ${want}`);
  writeFileSync(join(outDir, `${id}.zip`), zip);
}
process.exit(bad ? 1 : 0);
