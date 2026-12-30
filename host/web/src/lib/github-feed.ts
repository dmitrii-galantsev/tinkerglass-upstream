import proxyContract from "../../../../contract/mod-proxy.json" with { type: "json" };
import { githubModSource } from "#core/mod/source.ts";
import type { BuildKind, Discovery, GitHubTarget } from "#core/mod/builds.ts";
import { validTag } from "#core/mod/proxy.ts";
import { extraSources, parseExtraSources, type ExtraSource } from "./extra-sources.ts";

const key = "tg.github.sources";
type Preferences = { added: ExtraSource[]; hidden: string[] };
export function sourceFromInput(raw: string, kind: BuildKind): ExtraSource {
  const value = raw.trim();
  const short = /^[\w-]+\/[\w.-]+$/.test(value);
  const match = /^(?:https:\/\/)?(?:www\.)?github\.com\/([\w-]+\/[\w.-]+)(?:[/?#].*)?$/i.exec(value);
  const path = short ? value : match?.[1];
  if (!path || !["mod", "platform"].includes(kind)) throw new Error("Use owner/repo or a GitHub URL.");
  const { owner, repo } = githubModSource(`https://github.com/${path}`);
  const source = parseExtraSources(`${owner}/${repo}:${kind}`)[0];
  if (!source) throw new Error("Invalid GitHub repository.");
  return source;
}

export function loadPreferences(store?: Pick<Storage, "getItem">): Preferences {
  try {
    const value = JSON.parse((store ?? localStorage).getItem(key) ?? "{}");
    const added: ExtraSource[] = [];
    for (const item of value.added ?? []) {
      try {
        const source = sourceFromInput(item.repository, item.kind);
        if (!added.some(s => s.repository === source.repository)) added.push(source);
      } catch { continue; }
    }
    return { added, hidden: Array.isArray(value.hidden) ? value.hidden.filter((s: unknown) => typeof s === "string") : [] };
  } catch { return { added: [], hidden: [] }; }
}

export function savePreferences(value: Preferences, store?: Pick<Storage, "setItem">) {
  try { (store ?? localStorage).setItem(key, JSON.stringify(value)); return true; }
  catch { return false; }
}

export function sourceList(value: Preferences, defaults = extraSources()) {
  const sources = new Map<string, ExtraSource>();
  for (const s of [...defaults, ...value.added]) {
    if (!value.hidden.includes(s.repository) && !sources.has(s.repository)) sources.set(s.repository, s);
  }
  return [...sources.values()];
}

export type FeedItem = {
  repository: string; kind: BuildKind; type: "pull" | "repo" | "release" | "run";
  title: string; author: string; updated: string; url: string; action: string;
  state: string; commit?: string; run?: number; number?: number; draft?: boolean; stars?: number;
};

export function feedItems(data: Discovery): FeedItem[] {
  return [
    ...data.pulls.map((p): FeedItem => ({ ...p, type: "pull", updated: p.updatedAt, action: p.url, state: "Check build" })),
    ...data.repositories.map((r): FeedItem => ({ ...r, type: "repo", kind: "mod", title: r.description || r.repository,
      author: r.repository.split("/")[0], updated: r.updatedAt, url: `https://github.com/${r.repository}`,
      action: `https://github.com/${r.repository}`, state: "Check release" })),
  ];
}

export function matchesFeed(item: FeedItem, query: string) {
  const text = [item.repository, item.kind, item.title, item.author, item.number && `#${item.number}`, item.state, item.commit]
    .filter(Boolean).join(" ").toLowerCase();
  return query.trim().toLowerCase().split(/\s+/).every(term => text.includes(term));
}

const object = (v: unknown): v is Record<string, unknown> => !!v && typeof v === "object";
const login = (v: unknown, fallback: string) => object(v) && typeof v.login === "string" && /^[a-z0-9-]{1,39}$/i.test(v.login) ? v.login : fallback;

async function github(path: string): Promise<unknown> {
  const response = await fetch(`https://api.github.com/repos/${path}`, { credentials: "omit", signal: AbortSignal.timeout(12000) });
  if (!response.ok) throw new Error([403, 429].includes(response.status) ? "GitHub rate limit reached" : `GitHub HTTP ${response.status}`);
  return response.json();
}

export function runInfo(value: unknown) {
  if (!object(value) || typeof value.id !== "number" || !Number.isSafeInteger(value.id) || value.id < 1 ||
      typeof value.head_sha !== "string" || !/^[0-9a-f]{40}$/.test(value.head_sha)) throw new Error("Invalid GitHub run");
  const state = value.status !== "completed" ? "Building" : value.conclusion === "success" ? "CI passed" : "Failed";
  return { run: value.id, commit: value.head_sha, state };
}

export async function runCommit(target: Extract<GitHubTarget, { kind: "run" }>) {
  const info = runInfo(await github(`${target.source.owner}/${target.source.repo}/actions/runs/${target.run}`));
  if (info.run !== target.run) throw new Error("GitHub returned a different run.");
  if (info.state !== "CI passed") throw new Error(`Run #${info.run}: ${info.state}. Choose a successful run.`);
  return info.commit;
}

export async function repoActivity(source: ExtraSource, includeReleases: boolean) {
  const { repository, url, kind, owner } = source;
  const items: FeedItem[] = [];
  const errors: string[] = [];
  const pulls = new Map<number, ReturnType<typeof runInfo>>();
  const byCommit = new Map<string, ReturnType<typeof runInfo>>();
  const fetchRuns = async () => {
    const data = await github(`${repository}/actions/runs?per_page=30`);
    if (!object(data) || !Array.isArray(data.workflow_runs)) return;
    const artifacts = data.workflow_runs.some(row => object(row) && row.conclusion === "success")
      ? await github(`${repository}/actions/artifacts?per_page=100`).catch(e => { errors.push(String(e)); }) : undefined;
    const wanted = kind === "platform" ? proxyContract.build_artifacts.platform : [proxyContract.build_artifacts.mod];
    const seen = new Set<string>();
    for (const row of data.workflow_runs) {
      if (!object(row) || typeof row.created_at !== "string") continue;
      const info = runInfo(row);
      if (info.state === "CI passed" && object(artifacts) && Array.isArray(artifacts.artifacts)) {
        const ready = artifacts.artifacts.some(a => object(a) && object(a.workflow_run) && a.workflow_run.id === info.run &&
          a.workflow_run.head_sha === info.commit && a.expired === false && typeof a.name === "string" && wanted.includes(a.name));
        if (ready) info.state = "Ready";
        else if (artifacts.artifacts.length < 100) info.state = "No build";
      }
      if (!byCommit.has(info.commit) || info.state === "Ready") byCommit.set(info.commit, info);
      if (Array.isArray(row.pull_requests)) for (const p of row.pull_requests) {
        if (object(p) && typeof p.number === "number" && (!pulls.has(p.number) || pulls.get(p.number)?.commit === info.commit && info.state === "Ready")) pulls.set(p.number, info);
      }
      if (!includeReleases || !["push", "workflow_dispatch"].includes(String(row.event)) ||
          typeof row.head_branch !== "string" || seen.has(row.head_branch) || seen.size >= 4) continue;
      seen.add(row.head_branch);
      const link = `${url}/actions/runs/${info.run}`;
      items.push({ ...info, repository, kind, type: "run", title: row.head_branch, author: login(row.actor, owner),
        updated: row.created_at, url: link, action: link });
    }
  };
  const fetchReleases = async () => {
    if (!includeReleases) return;
    const data = await github(`${repository}/releases?per_page=10`);
    if (!Array.isArray(data)) return;
    for (const row of data) {
      if (!object(row) || !validTag(row.tag_name) || typeof row.published_at !== "string" || row.draft) continue;
      const link = `${url}/releases/tag/${row.tag_name}`;
      items.push({ repository, kind, type: "release", title: row.tag_name, author: login(row.author, owner),
        updated: row.published_at, url: link, action: kind === "platform" ? `${url}/tree/${row.tag_name}` : link,
        state: kind === "platform" ? "Check tag build" : "Check release" });
    }
  };
  for (const result of await Promise.allSettled([fetchRuns(), fetchReleases()])) {
    if (result.status === "rejected") errors.push(String(result.reason));
  }
  return { items, pulls, byCommit, errors };
}
