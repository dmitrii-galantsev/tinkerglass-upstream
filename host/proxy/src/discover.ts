// GitHub search-backed discovery of open PRs in the organization and repositories with the
// tinkerglass-mod topic. Cached for ten minutes; an upstream error serves the last result as
// stale for up to an hour.
import proxyContract from "../../../contract/mod-proxy.json" with { type: "json" };
import type { Discovery } from "../../core/src/mod/builds.ts";
import type { Forge } from "./forge.ts";
import { ProxyError } from "./http.ts";

export interface DiscoverContext {
  forge: Forge;
  now: () => number;
  log: (line: string) => void;
}

const record = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);
const REPO = /^[a-z0-9_.-]+\/[a-z0-9._-]+$/;
const SEARCH_ROWS = 50;
const FRESH_MS = 10 * 60_000;
const STALE_MS = 60 * 60_000;

function repositoryPath(value: unknown): string {
  if (typeof value !== "string") throw new Error("invalid discovered repository");
  const name = value.toLowerCase();
  if (!REPO.test(name) || name.includes("..") || name.split("/")[0].length > 39)
    throw new Error("invalid discovered repository");
  return name;
}

function searchUrl(path: string, query: string): string {
  const params = new URLSearchParams({ q: query, sort: "updated", order: "desc", per_page: String(SEARCH_ROWS) });
  return `${path}?${params.toString()}`;
}

function messageOf(error: unknown): string {
  return error instanceof Error ? error.message : String(error);
}

async function fetchAll(ctx: DiscoverContext): Promise<Discovery> {
  const owner = String(proxyContract.trusted_github_owner);
  if (!/^[A-Za-z0-9-]{1,39}$/.test(owner)) throw new ProxyError(500, "invalid trusted organization");
  const platformRepo = String(proxyContract.platform_repository).toLowerCase();
  const repoValue = await ctx.forge.api(searchUrl("/search/repositories", "topic:tinkerglass-mod archived:false"));
  if (!record(repoValue) || !Array.isArray(repoValue.items))
    throw new ProxyError(502, "invalid repository search response");
  const repositories: Discovery["repositories"] = [];
  const seenRepos = new Set<string>();
  for (const item of repoValue.items) {
    try {
      if (!record(item) || typeof item.private !== "boolean" || typeof item.stargazers_count !== "number" ||
          !Number.isSafeInteger(item.stargazers_count) || item.stargazers_count < 0 ||
          typeof item.updated_at !== "string" || typeof item.description !== "string" && item.description !== null)
        throw new Error("invalid repository search item");
      if (item.private) continue;
      const repository = repositoryPath(item.full_name);
      if (seenRepos.has(repository)) continue;
      seenRepos.add(repository);
      const description = typeof item.description === "string" ? item.description.slice(0, 300) : "";
      repositories.push({ repository, description, stars: item.stargazers_count, updatedAt: item.updated_at });
    } catch (error) {
      ctx.log(`discover: skipping repository search item: ${messageOf(error)}`);
    }
  }

  const issueValue = await ctx.forge.api(searchUrl("/search/issues", `is:pr is:open archived:false org:${owner}`));
  if (!record(issueValue) || !Array.isArray(issueValue.items))
    throw new ProxyError(502, "invalid pull request search response");
  const pulls: Discovery["pulls"] = [];
  const seen = new Set<string>();
  for (const item of issueValue.items) {
    try {
      if (!record(item) || typeof item.number !== "number" || !Number.isSafeInteger(item.number) || item.number <= 0 ||
          item.number > 0x7fffffff || typeof item.title !== "string" || typeof item.html_url !== "string" ||
          !record(item.user) || typeof item.user.login !== "string" ||
          typeof item.repository_url !== "string" || typeof item.updated_at !== "string" ||
          !(item.draft === undefined || typeof item.draft === "boolean"))
        throw new Error("invalid pull request search item");
      const repoMatch = /^https:\/\/api\.github\.com\/repos\/([^/]+\/[^/]+)$/i.exec(item.repository_url);
      if (!repoMatch) throw new Error("invalid pull request repository URL");
      const repository = repositoryPath(repoMatch[1]);
      if (repository !== platformRepo && !seenRepos.has(repository)) continue;
      if (!/^[A-Za-z0-9-]{1,39}$/.test(item.user.login))
        throw new Error("invalid pull request author");
      const url = `https://github.com/${repository}/pull/${item.number}`;
      if (item.html_url.toLowerCase() !== url) throw new Error("invalid pull request URL");
      const key = `${repository}#${item.number}`;
      if (seen.has(key)) continue;
      seen.add(key);
      pulls.push({
        repository, number: item.number, title: item.title.slice(0, 300), author: item.user.login,
        url, draft: item.draft === true, updatedAt: item.updated_at,
        kind: repository === platformRepo ? "platform" : "mod",
      });
    } catch (error) {
      ctx.log(`discover: skipping pull request search item: ${messageOf(error)}`);
    }
  }
  return { generatedAt: new Date(ctx.now()).toISOString(), stale: false, pulls, repositories };
}

export function createDiscovery(ctx: DiscoverContext): {
  get(beforeUpstream: () => void): Promise<Discovery>;
} {
  let cached: { at: number; data: Discovery } | undefined;
  let flight: Promise<Discovery> | undefined;
  return {
    async get(beforeUpstream) {
      if (cached && ctx.now() - cached.at < FRESH_MS) return { ...cached.data, stale: false };
      if (flight) return flight;
      flight = (async () => {
        try {
          beforeUpstream();
          const data = await fetchAll(ctx);
          cached = { at: ctx.now(), data };
          return { ...data, stale: false };
        } catch (error) {
          if (cached && ctx.now() - cached.at < STALE_MS) {
            ctx.log(`discover: ${messageOf(error)}; serving stale results`);
            return { ...cached.data, stale: true };
          }
          throw error;
        }
      })().finally(() => { flight = undefined; });
      return flight;
    },
  };
}
