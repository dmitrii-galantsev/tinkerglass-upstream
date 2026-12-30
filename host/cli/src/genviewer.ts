// Self-contained mod web pages as one committed file: `tg dev viewer --dir=<mod checkout>`
// bundles <mod>/web/viewer/main.ts, and `tg dev gui --dir=<mod checkout>` bundles
// <mod>/web/gui/main.ts, with esbuild (already in node_modules through vite) and inlines the result
// into the source page. Size limits come from the mod's contract.json. A host test rebuilds the
// page and fails when the committed file is stale.
import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import device from "../../../contract/device.json" with { type: "json" };
import { ROOT } from "./registry.ts";

const VIEWER_MARK = "/*VIEWER*/";
const GUI_MARK = "/*GUI*/";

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
    platform: "browser"; target: string[]; write: boolean; logLevel: "silent"; legalComments: "none"; tsconfigRaw: object; plugins: EsbuildPlugin[];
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

/** The viewer page imports only `panelLimits` from #tg/panel; the platform contract supplies its values. */
const panelStub = (): EsbuildPlugin => ({
  name: "panel-stub",
  setup(build) {
    build.onResolve({ filter: /^#tg\/panel$/ }, () => ({ path: "panel", namespace: "viewer" }));
    build.onLoad({ filter: /.*/, namespace: "viewer" }, () => ({
      contents: `export const panelLimits = { screencastRecordBytes: ${device.limits.screencast_record_max} };
        export const panelPaths = { stockBackground: ${JSON.stringify(device.paths.stock_background)} };`,
      loader: "js",
    }));
  },
});

type PageKind = "viewer" | "gui";

interface PageMod { modDir: string; entry: string; page: string; asset: string; limit: number; mark: string }

function pageLimit(dir: string, kind: PageKind): number {
  const contractPath = join(dir, "contract.json");
  if (!existsSync(contractPath)) throw new Error(`${dir}: no contract.json`);
  const contract = JSON.parse(readFileSync(contractPath, "utf8")) as {
    viewer?: { bytes?: unknown }; network?: { gui_max_bytes?: unknown };
  };
  return kind === "viewer" ? contract.viewer?.bytes as number : contract.network?.gui_max_bytes as number;
}

function pageMod(dir: string, kind: PageKind): PageMod {
  const modDir = resolve(dir);
  const limit = pageLimit(modDir, kind);
  if (typeof limit !== "number" || !Number.isInteger(limit) || limit <= 0)
    throw new Error(`${modDir}/contract.json: ${kind === "viewer" ? "viewer.bytes" : "network.gui_max_bytes"} must be a positive integer`);
  return {
    modDir, limit,
    entry: join(modDir, kind === "viewer" ? "web/viewer/main.ts" : "web/gui/main.ts"),
    page: join(modDir, kind === "viewer" ? "web/viewer/page.html" : "web/gui/page.html"),
    asset: join(modDir, kind === "viewer" ? "assets/viewer.html" : "assets/gui.html"),
    mark: kind === "viewer" ? VIEWER_MARK : GUI_MARK,
  };
}

async function bundle(m: PageMod, root: string, withPanelStub: boolean): Promise<string> {
  const esbuild = await loadEsbuild(root);
  const r = await esbuild.build({
    entryPoints: [m.entry],
    absWorkingDir: m.modDir,
    bundle: true,
    minify: true,
    format: "iife",
    platform: "browser",
    target: ["es2020"],
    write: false,
    logLevel: "silent",
    legalComments: "none",
    // not the tsconfig.json that happens to be above the checkout: the page is the same wherever it is built
    tsconfigRaw: { compilerOptions: { strict: true, target: "ES2023" } },
    plugins: withPanelStub ? [panelStub()] : [],
  });
  const out = r.outputFiles?.[0];
  if (!out) throw new Error("esbuild produced no output");
  return out.text;
}

async function buildPage(dir: string, kind: PageKind, root: string): Promise<string> {
  const m = pageMod(dir, kind);
  const js = await bundle(m, root, kind === "viewer");
  if (js.includes("</script")) throw new Error("the bundle holds </script: it cannot be inlined");
  const page = readFileSync(m.page, "utf8");
  if (!page.includes(m.mark)) throw new Error(`${m.page} has no ${m.mark}`);
  return page.replace(m.mark, () => js);
}

export interface ViewerBuild { bytes: number; limit: number; changed: boolean; asset: string }
export interface ViewerStatus { current: boolean; bytes: number; limit: number; asset: string; problem?: string }

async function writePage(dir: string, kind: PageKind, root: string): Promise<ViewerBuild> {
  const m = pageMod(dir, kind);
  const html = await buildPage(dir, kind, root);
  const have = existsSync(m.asset) ? readFileSync(m.asset, "utf8") : "";
  const changed = have !== html;
  if (changed) {
    mkdirSync(join(m.asset, ".."), { recursive: true });
    writeFileSync(m.asset, html);
  }
  return { bytes: Buffer.byteLength(html), limit: m.limit, changed, asset: m.asset };
}

async function pageStatus(dir: string, kind: PageKind, root: string): Promise<ViewerStatus> {
  const m = pageMod(dir, kind);
  const html = await buildPage(dir, kind, root);
  const bytes = Buffer.byteLength(html);
  if (!existsSync(m.asset)) return { current: false, bytes, limit: m.limit, asset: m.asset, problem: `${m.asset} is missing` };
  if (readFileSync(m.asset, "utf8") !== html) return { current: false, bytes, limit: m.limit, asset: m.asset, problem: `${m.asset} is stale` };
  if (bytes > m.limit) return { current: false, bytes, limit: m.limit, asset: m.asset, problem: `${bytes} bytes is over the limit of ${m.limit}` };
  return { current: true, bytes, limit: m.limit, asset: m.asset };
}

/** The page with the bundle in it. */
export function buildViewer(dir: string, root = ROOT): Promise<string> {
  return buildPage(dir, "viewer", root);
}

/** Writes the committed viewer page; `changed` says whether it differed. */
export function writeViewer(dir: string, root = ROOT): Promise<ViewerBuild> {
  return writePage(dir, "viewer", root);
}

/** Whether the committed viewer page belongs to the sources in front of it and fits the limit. */
export function viewerStatus(dir: string, root = ROOT): Promise<ViewerStatus> {
  return pageStatus(dir, "viewer", root);
}

/** The goggles' GUI page with the bundle in it. */
export function buildGui(dir: string, root = ROOT): Promise<string> {
  return buildPage(dir, "gui", root);
}

/** Writes the committed GUI page; `changed` says whether it differed. */
export function writeGui(dir: string, root = ROOT): Promise<ViewerBuild> {
  return writePage(dir, "gui", root);
}

/** Whether the committed GUI page belongs to the sources in front of it and fits the limit. */
export function guiStatus(dir: string, root = ROOT): Promise<ViewerStatus> {
  return pageStatus(dir, "gui", root);
}
