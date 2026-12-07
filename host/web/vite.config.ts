// SvelteKit (static output via adapter-static): every page is prerendered; the
// /app route runs client-only (WebUSB). TG_BASE sets the base path, e.g.
// /tinkerglass for a GitHub project page or /pr-42 for a preview.
import adapter from "@sveltejs/adapter-static";
import { sveltekit } from "@sveltejs/kit/vite";
import { createHash } from "node:crypto";
import { existsSync, readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { defineConfig } from "vite";
import { livePanels } from "../cli/src/panel-dev.ts";
import { modProxy } from "../cli/src/proxy-dev.ts";

const repo = fileURLToPath(new URL("../..", import.meta.url));
// the mod bundle `tg web` / CI copied in: the app and the service worker accept only this one
// (site.ts BUNDLE_SHA256), so a page never installs a bundle from another deploy
const bundle = fileURLToPath(new URL("static/bundle/tinkerglass.zip", import.meta.url));
const bundleSha256 = existsSync(bundle) ? createHash("sha256").update(readFileSync(bundle)).digest("hex") : "";

export default defineConfig({
  plugins: [
    modProxy(),
    livePanels(repo, JSON.parse(process.env.TG_LIVE_PANEL_MODS ?? "[]"), process.env.TG_LIVE_BUNDLE_DIR),
    sveltekit({
      adapter: adapter({ strict: true }),
      paths: { base: (process.env.TG_BASE ?? "") as "" | `/${string}` },
      // registered by the page (lib/update.svelte.ts): production builds only, with an update prompt
      serviceWorker: { register: false },
    }),
  ],
  define: { "import.meta.env.VITE_TG_BUNDLE_SHA256": JSON.stringify(bundleSha256) },
  // host/core and contract/ live outside host/web
  server: { fs: { allow: [repo] }, port: 5173 },
});
