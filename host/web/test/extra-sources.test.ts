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

test("source preferences round-trip, hide defaults, dedupe and tolerate unavailable storage", async () => {
  const { sourceFromInput, loadPreferences, savePreferences, sourceList } = await import("../src/lib/github-feed.ts");
  const added = sourceFromInput("https://github.com/Owner/New/pull/2?x=1", "mod");
  assert.deepEqual(added, sourceFromInput("owner/new", "mod"));
  for (const bad of ["owner", "bad/repo/other", "https://gitlab.com/test/test", "a/b:mod,c/d", "https://u@github.com/a/b", "a/.."])
    assert.throws(() => sourceFromInput(bad, "mod"));
  let data = "";
  const store = { getItem: () => data, setItem: (_: string, value: string) => { data = value; } };
  assert.ok(savePreferences({ added: [added, added, SOURCES[0]], hidden: [SOURCES[1].repository] }, store));
  const list = sourceList(loadPreferences(store), SOURCES);
  assert.deepEqual(list.map(x => x.repository), [SOURCES[0].repository, SOURCES[2].repository, "owner/new"]);
  const blocked = { getItem() { throw Error(); }, setItem() { throw Error(); } };
  assert.equal(savePreferences({ added: [], hidden: [] }, blocked), false);
  assert.deepEqual(sourceList(loadPreferences(blocked), SOURCES), SOURCES);
  data = '{"added":[{"repository":"a/b","kind":"mod","url":"https://wrong.invalid"}]}';
  assert.ok(loadPreferences(store).added.every(s => s.url === "https://github.com/a/b"));
});

test("search includes PR number, title, author and repository; channels do not leak", async () => {
  const { feedItems, runInfo } = await import("../src/lib/github-feed.ts");
  const { filterFeed } = await import("../src/lib/try-flow.ts");
  const rows = feedItems(base());
  assert.equal(filterFeed(rows, "#1 Zuim ORG pull", "All").length, 1);
  assert.equal(filterFeed(rows, "", "This site").length, 0);
  assert.equal(filterFeed(rows, "sounds", "Pull requests").length, 0);
  assert.equal(filterFeed(rows, "sounds", "Repositories").length, 1);
  const run = { id: 4, head_sha: "a".repeat(40), status: "in_progress" };
  assert.equal(runInfo(run).state, "Building");
  assert.equal(runInfo({ ...run, status: "completed", conclusion: "failure" }).state, "Failed");
  assert.equal(runInfo({ ...run, status: "completed", conclusion: "success" }).state, "CI passed");
  assert.throws(() => runInfo({ ...run, head_sha: "oops" }));
});

test("only an unexpired matching artifact makes a successful run ready", async (t) => {
  const { repoActivity } = await import("../src/lib/github-feed.ts");
  const sha = "a".repeat(40);
  let expired = false;
  t.mock.method(globalThis, "fetch", async (url: string) => Response.json(url.includes("/actions/artifacts")
    ? { artifacts: [{ name: "mod", expired, workflow_run: { id: 55, head_sha: sha } }] }
    : url.includes("/actions/runs") ? { workflow_runs: [{ id: 55, head_sha: sha, created_at: "2026-12-16", event: "push",
      status: "completed", conclusion: "success", head_branch: "main", pull_requests: [{ number: 2 }] }] }
    : [{ tag_name: "v1.0.0", published_at: "2026-12-15" }]));
  const source = SOURCES[1];
  const ready = await repoActivity(source, true);
  assert.equal(ready.pulls.get(2)?.state, "Ready");
  assert.equal(ready.items.find(i => i.type === "release")?.action, `${source.url}/releases/tag/v1.0.0`);
  expired = true;
  assert.equal((await repoActivity(source, true)).pulls.get(2)?.state, "No build");
});
