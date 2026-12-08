import { mkdirSync, writeFileSync } from "node:fs";
import { join, relative, resolve } from "node:path";
import { modSource } from "../../core/src/mod/source.ts";
import { compareModCounts, downloadProxiedMod, listKnownMods } from "../../core/src/mod-proxy.ts";
import { serveProxy } from "../../proxy/src/server.ts";
import { modReader } from "./mod-reader.ts";
import { proxyOptions } from "./proxy-options.ts";
import { MOD, register, ROOT } from "./registry.ts";

register(`${MOD}list`, {
  summary: "list available marketplace mods",
  usage: "tg mod list [--sort=downloads|stars] [--mod-proxy=<url>] [--proxy-dir=<dir>] [--proxy-config=<file>]",
  run: async (a, out) => {
    for (const flag of a.flags.keys())
      if (!["mod-proxy", "proxy-dir", "proxy-config", "sort", "json"].includes(flag)) throw new Error(`unknown mod list option --${flag}`);
    if (a.pos.length) throw new Error("mod list takes no arguments");
    for (const key of ["proxy-dir", "proxy-config", "mod-proxy"]) {
      const value = a.flags.get(key);
      if (value === true || value === "") throw new Error(`--${key} needs a value`);
    }
    const url = a.flags.get("mod-proxy");
    const sort = a.flags.get("sort");
    if (sort !== undefined && sort !== "downloads" && sort !== "stars")
      throw new Error("--sort must be downloads or stars");
    if (url && (a.flags.has("proxy-dir") || a.flags.has("proxy-config")))
      throw new Error("--proxy-dir and --proxy-config require a local proxy");
    const proxy = url ? null : await serveProxy({ ...proxyOptions(a, 0), port: 0, refresh: false });
    try {
      if (proxy) await proxy.proxy.refresh();
      const mods = await listKnownMods(proxy ? proxy.url : String(url));
      if (sort) mods.sort((a, b) => compareModCounts(a[sort], b[sort]) ||
        a.name.localeCompare(b.name) || a.source.url.localeCompare(b.source.url));
      const lines = mods.map((mod) =>
        `${mod.id} ${mod.version} ${mod.source.url} ${mod.tag} downloads=${mod.downloads} stars=${mod.stars ?? "unknown"}${mod.yanked ? ` (yanked: ${mod.yanked})` : ""}`);
      out(lines.join("\n") || "no mods available", { ok: true, mods });
      return 0;
    } finally { await proxy?.close(); }
  },
});

register(`${MOD}fetch`, {
  summary: "cache/register and download a mod release (shared mod proxy cache; --mod-proxy: running proxy)",
  usage: "tg mod fetch <repository URL> [--out=<file>] [--mod-proxy=<url>] [--proxy-dir=<dir>] [--proxy-config=<file>] [--allow-unattested]",
  run: async (a, out) => {
    for (const flag of a.flags.keys())
      if (!["out", "mod-proxy", "proxy-dir", "proxy-config", "allow-unattested", "json"].includes(flag)) throw new Error(`unknown mod fetch option --${flag}`);
    if (a.pos.length !== 1) throw new Error("provide one mod repository URL");
    const output = a.flags.get("out");
    if (output === true || output === "") throw new Error("--out needs a file path");
    for (const key of ["proxy-dir", "proxy-config", "mod-proxy"]) {
      const value = a.flags.get(key);
      if (value === true || value === "") throw new Error(`--${key} needs a value`);
    }
    const source = modSource(a.pos[0]);
    const release = await (async () => {
      if (a.flags.has("mod-proxy")) return modReader(a)(source);
      const proxy = await serveProxy({ ...proxyOptions(a, 0), port: 0, refresh: false });
      try { return await downloadProxiedMod(proxy.url, source, undefined, { unattested: a.flags.has("allow-unattested") }); }
      finally { await proxy.close(); }
    })();
    const file = output
      ? resolve(output)
      : join(ROOT, "out", `${release.source.repo}-${release.mod.meta.manifest.version}.zip`);
    if (!output) mkdirSync(join(ROOT, "out"), { recursive: true });
    writeFileSync(file, release.archive, { flag: "wx" });
    const path = relative(process.cwd(), file);
    out(`${path}: ${release.mod.meta.manifest.id} ${release.mod.meta.manifest.version}`, {
      ok: true, path, source: release.source.url, tag: release.tag, releaseId: release.releaseId,
      assetId: release.assetId, sha256: release.digest,
    });
    return 0;
  },
});
