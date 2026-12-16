import assert from "node:assert/strict";
import { test } from "node:test";
import type { Discovery } from "../../core/src/mod/builds.ts";
import {
  fetchExtraDiscovery, mergeDiscovery, parseExtraSources, withExtraSources, type ExtraSource,
} from "../src/lib/extra-sources.ts";

const SOURCES: ExtraSource[] = parseExtraSources(
  "dmitrii-galantsev/tinkerglass-upstream:platform,MacieGx/tinkerglass-mod-analog:mod,MacieGx/tinkerglass:platform",
);

const base = (): Discovery => ({
  generatedAt: "2026-12-16T00:00:00Z", stale: false,
  pulls: [{
    repository: "tinkerglass-org/tinkerglass", number: 1, title: "org pull", author: "zuim",
    url: "https://github.com/tinkerglass-org/tinkerglass/pull/1", draft: false,
    updatedAt: "2026-12-16T00:00:00Z", kind: "platform",
  }],
  repositories: [{ repository: "tinkerglass-org/tinkerglass-mod-sounds", description: "sounds", stars: 3, updatedAt: "2026-12-16T00:00:00Z" }],
});

function pullsResponse(repo: string, number: number, title: string) {
  return new Response(JSON.stringify([{
    number, title, html_url: `https://github.com/${repo}/pull/${number}`,
    user: { login: "MacieGx" }, updated_at: "2026-12-16T01:00:00Z", draft: false,
  }]), { status: 200, headers: { "content-type": "application/json" } });
}

function repoResponse(description: string, stars: number) {
  return new Response(JSON.stringify({
    description, stargazers_count: stars, updated_at: "2026-12-16T01:00:00Z",
  }), { status: 200, headers: { "content-type": "application/json" } });
}

test("extra source config parses the site env list and rejects malformed entries", () => {
  assert.deepEqual(SOURCES.map((source) => [source.repository, source.kind]), [
    ["dmitrii-galantsev/tinkerglass-upstream", "platform"],
    ["maciegx/tinkerglass-mod-analog", "mod"],
    ["maciegx/tinkerglass", "platform"],
  ]);
  assert.deepEqual(parseExtraSources(undefined), []);
  assert.deepEqual(parseExtraSources(" , owner/repo-bad-kind, bad entry, owner/repo:platform, owner/repo:mod ").map((s) => s.repository), ["owner/repo"]);
});

test("extra sources fetch public PRs and mod repositories, marked untrusted and merged with the org results", async () => {
  const requested: string[] = [];
  const fetchImpl = (async (input: string | URL | Request) => {
    const url = String(input);
    requested.push(url);
    if (url.includes("dmitrii-galantsev/tinkerglass-upstream/pulls")) return pullsResponse("dmitrii-galantsev/tinkerglass-upstream", 4, "web previews");
    if (url.includes("maciegx/tinkerglass-mod-analog/pulls")) return pullsResponse("maciegx/tinkerglass-mod-analog", 8, "analog work");
    if (url.endsWith("/repos/maciegx/tinkerglass-mod-analog")) return repoResponse("Analog video", 2);
    if (url.includes("maciegx/tinkerglass/pulls")) return pullsResponse("maciegx/tinkerglass", 3, "analog platform");
    if (url.includes("tinkerglass-org/tinkerglass/pull/1")) return new Response("", { status: 404 });
    return new Response("not found", { status: 404 });
  }) as typeof fetch;
  const extra = await fetchExtraDiscovery(SOURCES, fetchImpl);
  assert.deepEqual(extra.notes, []);
  const merged = mergeDiscovery(base(), extra, extra.notes);
  assert.deepEqual(merged.pulls.map((pull) => [pull.repository, pull.number, pull.kind]), [
    ["tinkerglass-org/tinkerglass", 1, "platform"],
    ["dmitrii-galantsev/tinkerglass-upstream", 4, "platform"],
    ["maciegx/tinkerglass-mod-analog", 8, "mod"],
    ["maciegx/tinkerglass", 3, "platform"],
  ]);
  const extraPulls = merged.pulls.filter((pull) => pull.source);
  assert.equal(extraPulls.every((pull) => pull.trusted === false && pull.source === pull.repository), true);
  assert.equal(merged.pulls[0].trusted, undefined);
  assert.deepEqual(merged.repositories.map((repo) => repo.repository), [
    "tinkerglass-org/tinkerglass-mod-sounds", "maciegx/tinkerglass-mod-analog",
  ]);
  assert.equal(merged.repositories[1].trusted, false);
  assert.equal(merged.repositories[1].stars, 2);
  assert.equal(requested.some((url) => url.includes("dmitrii-galantsev/tinkerglass-upstream/pulls?state=open")), true);
});

test("extra sources dedupe entries already returned by the org discovery", async () => {
  const duplicate = parseExtraSources("tinkerglass-org/tinkerglass:platform");
  const fetchImpl = (async () => pullsResponse("tinkerglass-org/tinkerglass", 1, "org pull")) as typeof fetch;
  const extra = await fetchExtraDiscovery(duplicate, fetchImpl);
  const merged = mergeDiscovery(base(), extra);
  assert.equal(merged.pulls.length, 1);
  assert.equal(merged.pulls[0].title, "org pull");
});

test("rate-limited extra sources keep the org results and report a terse note", async () => {
  const fetchImpl = (async () => new Response(JSON.stringify({ message: "API rate limit exceeded" }), {
    status: 403, headers: { "x-ratelimit-remaining": "0" },
  })) as typeof fetch;
  const result = await withExtraSources(base(), SOURCES, fetchImpl);
  assert.deepEqual(result.pulls.map((pull) => pull.number), [1]);
  assert.match(result.notice ?? "", /rate limit/i);
  assert.doesNotMatch(result.notice ?? "", /API rate limit exceeded/);
});

test("an unreachable extra source does not hide the other sources or the org results", async () => {
  const fetchImpl = (async (input: string | URL | Request) => {
    const url = String(input);
    if (url.includes("dmitrii-galantsev")) throw new Error("network down");
    if (url.includes("maciegx/tinkerglass-mod-analog/pulls")) return pullsResponse("maciegx/tinkerglass-mod-analog", 8, "analog work");
    if (url.endsWith("/repos/maciegx/tinkerglass-mod-analog")) return repoResponse("Analog video", 2);
    if (url.includes("maciegx/tinkerglass/pulls")) return pullsResponse("maciegx/tinkerglass", 3, "analog platform");
    return new Response("not found", { status: 404 });
  }) as typeof fetch;
  const result = await withExtraSources(base(), SOURCES, fetchImpl);
  assert.deepEqual(result.pulls.map((pull) => pull.number), [1, 8, 3]);
  assert.deepEqual(result.repositories.map((repo) => repo.repository), [
    "tinkerglass-org/tinkerglass-mod-sounds", "maciegx/tinkerglass-mod-analog",
  ]);
  assert.match(result.notice ?? "", /network down/);
});

test("no configured extra sources leaves discovery untouched", async () => {
  const untouched = base();
  const result = await withExtraSources(untouched, [], (async () => {
    throw new Error("should not fetch");
  }) as typeof fetch);
  assert.equal(result, untouched);
  assert.equal(result.notice, undefined);
});
