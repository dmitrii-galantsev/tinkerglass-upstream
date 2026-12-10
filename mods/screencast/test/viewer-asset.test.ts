// The committed page belongs to the sources in front of it, fits the limit, and the test server
// hands it out: the asset is generated, so it is checked like generated protobuf code.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import device from "../../../contract/device.json" with { type: "json" };
import { buildViewer, viewerStatus, VIEWER_ASSET } from "../../../host/cli/src/genviewer.ts";
import { ROOT } from "../../../host/cli/src/registry.ts";
import { startViewerServer } from "./viewer_server.ts";

const committed = () => readFileSync(join(ROOT, VIEWER_ASSET), "utf8");

test("the committed viewer.html equals a fresh build", async () => {
  const status = await viewerStatus();
  assert.equal(status.problem, undefined, status.problem);
  assert.equal(committed(), await buildViewer());
  assert.equal(committed(), await buildViewer(), "a build is deterministic");
});

test("the page is under limits.screencast_viewer_bytes", () => {
  const bytes = Buffer.byteLength(committed());
  assert.ok(bytes <= device.limits.screencast_viewer_bytes, `${bytes} bytes`);
  assert.ok(bytes < 60_000, `the plan's target is under 60 KB: ${bytes}`);
});

test("the page is one self-contained black page with a video and one chip", () => {
  const html = committed();
  assert.match(html, /<video[^>]*\bmuted\b/);
  assert.match(html, /<video[^>]*\bplaysinline\b/);
  assert.match(html, /<video[^>]*\/?>/);
  assert.match(html, /disableRemotePlayback/);
  assert.equal((html.match(/<script/g) ?? []).length, 1, "one inlined script");
  assert.ok(!/<script[^>]+src=/.test(html), "nothing to fetch for the script");
  assert.ok(!html.includes("\u2014"), "no em dash");
  assert.ok(!/https?:\/\//.test(html), "no link out of the page");
});

test("the test server serves the page at / and refuses the rest cleanly", async () => {
  const server = await startViewerServer();
  try {
    const page = await fetch(`${server.url}/`);
    assert.equal(page.status, 200);
    assert.match(page.headers.get("content-type") ?? "", /text\/html/);
    assert.equal(await page.text(), committed());
    const missing = await fetch(`${server.url}/nope`);
    assert.equal(missing.status, 404);
    const wrong = await fetch(`${server.url}/`, { method: "POST" });
    assert.equal(wrong.status, 405);
    assert.ok(server.requests.some((r) => r === "GET /nope"));
  } finally {
    await server.close();
  }
});
