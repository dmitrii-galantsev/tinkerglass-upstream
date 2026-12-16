// Extra discovery sources for this site build: public GitHub REST, client side. Entries stay
// untrusted (not curated by tinkerglass-org) and never replace the proxy's own results.
import type { BuildKind, Discovery } from "#core/mod/builds.ts";

export type ExtraSourceKind = "platform" | "mod";
export interface ExtraSource {
  owner: string;
  repo: string;
  repository: string;
  url: string;
  kind: ExtraSourceKind;
}

export interface ExtraDiscovery {
  pulls: Discovery["pulls"];
  repositories: Discovery["repositories"];
}

const OWNER = /^[A-Za-z0-9-]{1,39}$/;
const NAME = /^[A-Za-z0-9._-]{1,100}$/;
const AUTHOR = /^[A-Za-z0-9-]{1,39}$/;
const GITHUB_API = "https://api.github.com";
export const EXTRA_SOURCE_TRUST_NOTE = "not trusted by tinkerglass-org";

export function parseExtraSources(value: string | undefined): ExtraSource[] {
  if (!value) return [];
  const sources: ExtraSource[] = [];
  const seen = new Set<string>();
  for (const raw of value.split(",")) {
    const entry = raw.trim();
    if (!entry) continue;
    const match = /^([^/:]+)\/([^:]+):(platform|mod)$/.exec(entry);
    if (!match) continue;
    const [, owner, name, kind] = match;
    if (!OWNER.test(owner) || !NAME.test(name) || name.includes("..")) continue;
    const repository = `${owner}/${name}`.toLowerCase();
    if (seen.has(repository)) continue;
    seen.add(repository);
    sources.push({
      owner: owner.toLowerCase(), repo: name.toLowerCase(), repository,
      url: `https://github.com/${repository}`, kind: kind as ExtraSourceKind,
    });
  }
  return sources;
}

const configured = (): ExtraSource[] =>
  parseExtraSources(import.meta.env?.VITE_TG_EXTRA_SOURCES);

export function extraSources(): ExtraSource[] {
  return configured();
}

const record = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

function pullFrom(value: unknown, source: ExtraSource): Discovery["pulls"][number] | undefined {
  if (!record(value) || typeof value.number !== "number" || !Number.isSafeInteger(value.number) ||
      value.number <= 0 || value.number > 0x7fffffff || typeof value.title !== "string" ||
      typeof value.html_url !== "string" || !record(value.user) || typeof value.user.login !== "string" ||
      typeof value.updated_at !== "string" || !AUTHOR.test(value.user.login))
    return undefined;
  const url = `${source.url}/pull/${value.number}`;
  if (value.html_url.toLowerCase() !== url) return undefined;
  if (value.draft !== undefined && typeof value.draft !== "boolean") return undefined;
  return {
    repository: source.repository, number: value.number, title: value.title.slice(0, 300),
    author: value.user.login, url, draft: value.draft === true, updatedAt: value.updated_at,
    ...(record(value.head) && typeof value.head.sha === "string" && /^[a-f0-9]{40}$/.test(value.head.sha) ? { commit: value.head.sha } : {}),
    kind: source.kind as BuildKind, source: source.repository, trusted: false,
  };
}

function repoFrom(value: unknown, source: ExtraSource): Discovery["repositories"][number] | undefined {
  if (!record(value) || typeof value.description !== "string" && value.description !== null ||
      typeof value.stargazers_count !== "number" || !Number.isSafeInteger(value.stargazers_count) ||
      value.stargazers_count < 0 || typeof value.updated_at !== "string")
    return undefined;
  return {
    repository: source.repository,
    description: typeof value.description === "string" ? value.description.slice(0, 300) : "",
    stars: value.stargazers_count, updatedAt: value.updated_at,
    source: source.repository, trusted: false,
  };
}

export interface ExtraFetchResult extends ExtraDiscovery {
  notes: string[];
}

async function getJson(fetchImpl: typeof fetch, url: string): Promise<
  { ok: true; value: unknown } | { ok: false; rateLimited: boolean; message: string }> {
  let response: Response;
  try {
    response = await fetchImpl(url, { signal: AbortSignal.timeout(12000), credentials: "omit", headers: { accept: "application/vnd.github+json" } });
  } catch (e) {
    return { ok: false, rateLimited: false, message: e instanceof Error ? e.message : String(e) };
  }
  if (!response.ok) {
    const remaining = response.headers.get("x-ratelimit-remaining");
    const rateLimited = response.status === 429 || (response.status === 403 && (remaining === "0" || remaining === null));
    return {
      ok: false, rateLimited,
      message: rateLimited ? "GitHub API rate limit reached; extra sources are incomplete." : `GitHub API HTTP ${response.status}`,
    };
  }
  try { return { ok: true, value: await response.json() }; }
  catch { return { ok: false, rateLimited: false, message: "invalid GitHub API JSON" }; }
}

export async function fetchExtraDiscovery(
  sources: ExtraSource[], fetchImpl: typeof fetch = fetch,
): Promise<ExtraFetchResult> {
  const pulls: ExtraDiscovery["pulls"] = [];
  const repositories: ExtraDiscovery["repositories"] = [];
  const notes: string[] = [];
  let rateLimited = false;
  for (const source of sources) {
    if (rateLimited) break;
    const pullsUrl = `${GITHUB_API}/repos/${source.repository}/pulls?state=open&per_page=30&sort=updated&direction=desc`;
    const pullsResult = await getJson(fetchImpl, pullsUrl);
    if (!pullsResult.ok) {
      if (!notes.includes(pullsResult.message)) notes.push(pullsResult.message);
      if (pullsResult.rateLimited) { rateLimited = true; break; }
      continue;
    }
    if (!Array.isArray(pullsResult.value)) {
      const message = "invalid GitHub pull request list";
      if (!notes.includes(message)) notes.push(message);
      continue;
    }
    for (const item of pullsResult.value) {
      const pull = pullFrom(item, source);
      if (pull) pulls.push(pull);
    }
    if (source.kind === "mod") {
      const repoResult = await getJson(fetchImpl, `${GITHUB_API}/repos/${source.repository}`);
      if (!repoResult.ok) {
        if (!notes.includes(repoResult.message)) notes.push(repoResult.message);
        if (repoResult.rateLimited) { rateLimited = true; break; }
        continue;
      }
      const repo = repoFrom(repoResult.value, source);
      if (repo) repositories.push(repo);
    }
  }
  return { pulls, repositories, notes };
}

export function mergeDiscovery(base: Discovery, extra: ExtraDiscovery, notes: string[] = []): Discovery {
  if (base.notice) notes = [base.notice, ...notes];
  const pullKeys = new Set(base.pulls.map((pull) => `${pull.repository}#${pull.number}`));
  const pullKeysExtra = new Set<string>();
  const pulls = [...base.pulls];
  for (const pull of extra.pulls) {
    const key = `${pull.repository}#${pull.number}`;
    if (pullKeys.has(key) || pullKeysExtra.has(key)) continue;
    pullKeysExtra.add(key);
    pulls.push(pull);
  }
  const repoKeys = new Set(base.repositories.map((repo) => repo.repository));
  const repositories = [...base.repositories];
  for (const repo of extra.repositories) {
    if (repoKeys.has(repo.repository)) continue;
    repoKeys.add(repo.repository);
    repositories.push(repo);
  }
  return {
    ...base, pulls, repositories,
    ...(notes.length ? { notice: notes.join(" ") } : {}),
  };
}

export async function withExtraSources(base: Discovery, sources = extraSources(), fetchImpl: typeof fetch = fetch) {
  if (!sources.length) return base;
  const extra = await fetchExtraDiscovery(sources, fetchImpl);
  return mergeDiscovery(base, extra, extra.notes);
}
