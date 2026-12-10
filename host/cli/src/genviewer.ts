// The phone viewer page as one committed file: `./tg dev viewer` bundles and minifies
// mods/screencast/web/viewer/main.ts with esbuild (already in node_modules through vite) and
// inlines it into page.html. A host test rebuilds it and fails when the committed file is stale.
import { readFileSync, writeFileSync } from "node:fs";
import { existsSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import device from "../../../contract/device.json" with { type: "json" };
import { ROOT } from "./registry.ts";

export const VIEWER_ENTRY = "mods/screencast/web/viewer/main.ts";
export const VIEWER_PAGE = "mods/screencast/web/viewer/page.html";
export const VIEWER_ASSET = "mods/screencast/assets/viewer.html";
export const VIEWER_LIMIT: number = device.limits.screencast_viewer_bytes;

const PAGE_MARK = "/*VIEWER*/";

/** Just what this file uses of esbuild's API: the package's own types are not a dependency here. */
interface EsbuildPlugin {
  name: string;
  setup(build: {
    onResolve: (o: { filter: RegExp }, cb: (a: { path: string }) => { path: string; namespace?: string }) => void;
    onLoad: (o: { filter: RegExp; namespace?: string }, cb: () => { contents: string; loader: string }) => void;
  }): void;
}
interface Esbuild {
  build(o: {
    entryPoints: string[]; absWorkingDir: string; bundle: boolean; minify: boolean; format: "iife";
    platform: "browser"; target: string[]; write: boolean; logLevel: "silent"; legalComments: "none"; plugins: EsbuildPlugin[];
  }): Promise<{ outputFiles?: { text: string }[] }>;
}

/** esbuild as vite's dependency, hoisted or in pnpm's store. */
async function loadEsbuild(root: string): Promise<Esbuild> {
  const name = "esbuild";                   // a variable, so TypeScript does not need its types
  try {
    return await import(name) as Esbuild;
  } catch {
    const store = join(root, "node_modules/.pnpm");
    const dir = existsSync(store)
      && readdirSync(store).filter((d) => d.startsWith("esbuild@")).map((d) => join(store, d, "node_modules/esbuild/lib/main.js"))
        .find((p) => existsSync(p));
    if (!dir) throw new Error("esbuild is not installed: run pnpm install");
    const mod = await import(pathToFileURL(dir).href) as { build: Esbuild["build"] };
    return { build: mod.build };
  }
}

/** The page needs wire.ts's record limit, not the whole device contract: a stub of that one field. */
const contractStub = (): EsbuildPlugin => ({
  name: "contract-stub",
  setup(build) {
    build.onResolve({ filter: /^#core\/contract\.ts$/ }, () => ({ path: "contract", namespace: "viewer" }));
    build.onLoad({ filter: /.*/, namespace: "viewer" }, () => ({
      contents: `export const device = { limits: { screencast_record_max: ${device.limits.screencast_record_max} } };`,
      loader: "js",
    }));
  },
});

async function bundle(root: string): Promise<string> {
  const esbuild = await loadEsbuild(root);
  const r = await esbuild.build({
    entryPoints: [join(root, VIEWER_ENTRY)],
    absWorkingDir: root,
    bundle: true,
    minify: true,
    format: "iife",
    platform: "browser",
    target: ["es2020"],
    write: false,
    logLevel: "silent",
    legalComments: "none",
    plugins: [contractStub()],
  });
  const out = r.outputFiles?.[0];
  if (!out) throw new Error("esbuild produced no output");
  return out.text;
}

/** The page with the bundle in it. */
export async function buildViewer(root = ROOT): Promise<string> {
  const js = await bundle(root);
  if (js.includes("</script")) throw new Error("the bundle holds </script: it cannot be inlined");
  const page = readFileSync(join(root, VIEWER_PAGE), "utf8");
  if (!page.includes(PAGE_MARK)) throw new Error(`${VIEWER_PAGE} has no ${PAGE_MARK}`);
  return page.replace(PAGE_MARK, () => js);
}

export interface ViewerBuild { bytes: number; limit: number; changed: boolean }

/** Writes the committed page; `changed` says whether it differed. */
export async function writeViewer(root = ROOT): Promise<ViewerBuild> {
  const html = await buildViewer(root);
  const path = join(root, VIEWER_ASSET);
  const have = existsSync(path) ? readFileSync(path, "utf8") : "";
  const changed = have !== html;
  if (changed) writeFileSync(path, html);
  return { bytes: Buffer.byteLength(html), limit: VIEWER_LIMIT, changed };
}

export interface ViewerStatus { current: boolean; bytes: number; limit: number; problem?: string }

/** Whether the committed page belongs to the sources in front of it and fits the limit. */
export async function viewerStatus(root = ROOT): Promise<ViewerStatus> {
  const html = await buildViewer(root);
  const bytes = Buffer.byteLength(html);
  const path = join(root, VIEWER_ASSET);
  if (!existsSync(path)) return { current: false, bytes, limit: VIEWER_LIMIT, problem: `${VIEWER_ASSET} is missing` };
  if (readFileSync(path, "utf8") !== html) return { current: false, bytes, limit: VIEWER_LIMIT, problem: `${VIEWER_ASSET} is stale` };
  if (bytes > VIEWER_LIMIT) return { current: false, bytes, limit: VIEWER_LIMIT, problem: `${bytes} bytes is over the limit of ${VIEWER_LIMIT}` };
  return { current: true, bytes, limit: VIEWER_LIMIT };
}
