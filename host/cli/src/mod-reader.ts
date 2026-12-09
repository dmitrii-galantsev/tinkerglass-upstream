import { fetchGitHubMod, fetchPublicMod } from "../../core/src/github-mod.ts";
import { downloadProxiedMod, modProxyUrl } from "../../core/src/mod-proxy.ts";
import { githubModSource, type ModSource } from "../../core/src/mod/source.ts";
import type { Args } from "./registry.ts";

export function modReader(a: Args) {
  const value = a.flags.get("mod-proxy");
  if (value === true || value === "") throw new Error("--mod-proxy needs a URL");
  const proxy = value ? modProxyUrl(value) : undefined;
  if (typeof a.flags.get("allow-unattested") === "string") throw new Error("--allow-unattested takes no value");
  const unattested = a.flags.has("allow-unattested");
  return (source: ModSource, tag?: string) => {
    if (proxy) return downloadProxiedMod(proxy, source, tag, { unattested });
    if (new URL(source.url).hostname !== "github.com")
      throw new Error(`${source.url} is not on github.com; use a proxy supporting this host`);
    const github = githubModSource(source.url);
    const token = process.env.TG_PROXY_TOKEN_GITHUB_COM || process.env.GITHUB_TOKEN;
    if (!token) return fetchPublicMod(github, fetch, tag);
    const headers = { Authorization: `Bearer ${token}` };
    return fetchGitHubMod(github, {
      repository: (repo) => fetch(`https://api.github.com/repos/${repo.owner}/${repo.repo}`, {
        headers: { ...headers, Accept: "application/vnd.github+json" }, redirect: "error",
      }),
      release: (repo, requested) => fetch(`https://api.github.com/repos/${repo.owner}/${repo.repo}/releases/${requested === undefined ? "latest" : `tags/${encodeURIComponent(requested)}`}`, {
        headers: { ...headers, Accept: "application/vnd.github+json" }, redirect: "error",
      }),
      asset: async (repo, _tag, id) => {
        const apiUrl = `https://api.github.com/repos/${repo.owner}/${repo.repo}/releases/assets/${id}`;
        const response = await fetch(apiUrl, {
          headers: { ...headers, Accept: "application/octet-stream" }, redirect: "manual",
        });
        if (response.status < 300 || response.status >= 400) return response;
        const location = response.headers.get("location");
        if (!location) throw new Error("GitHub asset redirect has no location");
        const url = new URL(location, apiUrl);
        if (url.protocol !== "https:" || !["github.com", "release-assets.githubusercontent.com"].includes(url.hostname) ||
            url.username || url.password)
          throw new Error("unexpected GitHub release download host");
        return fetch(url, { credentials: "omit", redirect: "error" });
      },
      allowApiAsset: true,
    }, tag);
  };
}
