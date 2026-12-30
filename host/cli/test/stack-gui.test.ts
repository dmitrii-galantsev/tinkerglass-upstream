// tg dev stack gui's server with a stand-in tg: who may call it, one operation at a time, cancel,
// and that the goggles commands are exactly the ones a click asked for, with the confirmation the
// preview gave. No real tg, git, gh or adb runs here.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { chmodSync, existsSync, readFileSync, writeFileSync } from "node:fs";
import type { Server } from "node:http";
import type { AddressInfo } from "node:net";
import { join } from "node:path";
import { after, test } from "node:test";
import { setTimeout as sleep } from "node:timers/promises";
import { tmpDir } from "../../leftovers.ts";
import { gui } from "../src/stack-gui.ts";

const dir = tmpDir("stackgui-"), log = join(dir, "tg.log");
const SHA = "a".repeat(40);
const stack = { ok: true, branch: "b", head: SHA, mods: [{ id: "analog", off: false }, { id: "network", off: false }, { id: "sounds", off: true }], bumps: [] };
writeFileSync(join(dir, "tg"), `#!/bin/sh
echo "$*" >> ${log}
case "$*" in
  "dev stack --json") echo '${JSON.stringify(stack)}';;
  "dev stack refresh --dry-run --json") echo '{"log":"looking at upstream"}'; echo '{"ok":true,"steps":[{"what":"mod analog","result":"pending","from":"v1","to":"v2"}]}';;
  "dev stack refresh --json") echo '{"log":"analog: checking v2"}'; echo '{"ok":false,"steps":[{"what":"mod analog","result":"kept","from":"v1","to":"v2","detail":"does not build"}]}'; exit 1;;
  "goggles --json") echo '{"ok":true,"goggles":[{"id":"3c4d","transportId":"7","name":"tinkerglass-3c4d","version":"0.5.0"}]}';;
  "dev stack pack --json") echo '{"log":"packing analog"}'; echo '{"ok":true,"core":"/x/core.zip","mods":[{"id":"analog","zip":"/x/analog.zip"},{"id":"network","zip":"/x/network.zip"}]}';;
  "--goggles 3c4d install --bundle=/x/core.zip /x/analog.zip /x/network.zip --dry-run --json") cat ${join(dir, "review.json")};;
  "--goggles 3c4d install --bundle=/x/core.zip /x/analog.zip /x/network.zip --yes") echo "uploading"; echo "installed and healthy";;
  "--goggles 3c4d rollback") echo '{"ok":false,"error":"nothing to roll back to"}'; exit 1;;
  "dev build --experimental") echo "compiling"; exec sleep 30;;
  "dev stack pick analog pr 21 --json") echo '{"ok":true,"message":"analog: pull request #21"}';;
  "dev stack pick analog local /ws/grade --json") echo '{"ok":false,"error":"/ws/grade holds no mod.json, not analog"}'; exit 1;;
  "dev stack off sounds --undo --json"|"dev stack bump --merge analog on --json") echo '{"ok":true,"message":"done"}';;
  "dev stack bump analog local /ws/grade --json") echo '{"ok":true,"steps":[],"bumps":[{"what":"analog grade","result":"bumped","before":"${SHA}","after":"${SHA}"}]}';;
  "dev stack bump all --json") echo '{"ok":false,"steps":[],"bumps":[{"what":"analog grade","result":"kept","detail":"conflict"}]}'; exit 1;;
  "dev stack push analog fork users/me/grade --confirm=${SHA} --json"|"dev stack push platform --confirm=${SHA} --json"|"dev stack undo 3 --confirm=${SHA} --json") echo '{"ok":true,"message":"pushed"}';;
  "dev stack sources analog --json"|"dev stack sources analog --hint --json") echo '{"ok":true,"id":"analog","n":'$(wc -l < ${log})'}';;
  "dev stack diff analog ${SHA} ${SHA} --json"|"dev stack hint platform ${SHA} ${SHA} --json"|"dev stack platform --json") echo '{"ok":true}';;
  *) echo '{"ok":false,"error":"unexpected: '"$*"'"}'; exit 1;;
esac
`);
chmodSync(join(dir, "tg"), 0o755);
const reviewed = (id: string) => writeFileSync(join(dir, "review.json"), `${JSON.stringify({ ok: true, dryRun: true, dir: "v1-abc", changes: [{ action: "update", id }], warnings: ["w"], bootStart: true })}\n`);
reviewed("analog");

const server: Server = gui(dir, { tg: [join(dir, "tg")] });
await new Promise<void>((done) => server.listen(0, "127.0.0.1", done));
after(() => server.close());
const port = (server.address() as AddressInfo).port, base = `http://127.0.0.1:${port}`;
const page = await (await fetch(base)).text();
const token = /name="tg-token" content="([0-9a-f]{48})"/.exec(page)![1];
const call = async (path: string, body?: object, headers: Record<string, string> = { "x-tg-token": token }) => {
  const r = await fetch(base + path, { method: body ? "POST" : "GET", headers: { ...headers, ...(body ? { "content-type": "application/json" } : {}) }, body: body && JSON.stringify(body) });
  return { status: r.status, json: await r.json() as Record<string, any> };
};
const calls = () => existsSync(log) ? readFileSync(log, "utf8").trim().split("\n") : [];
/** start an operation and wait for its end */
async function op(kind: string, body: object = {}) {
  const started = await call("/api/op", { kind, ...body });
  if (started.status !== 200) return started;
  for (;;) {
    const { json } = await call("/api/op");
    if (!json.op.running) return { status: 200, json: json.op as Record<string, any> };
    await sleep(20);
  }
}

test("only this machine's page may call it: Host, Origin and the page's token are checked", async () => {
  const r = await fetch(base);
  assert.match(r.headers.get("content-security-policy")!, /default-src 'none'; script-src 'nonce-[^']+'; style-src 'nonce-/);
  assert.equal(r.headers.get("x-frame-options"), "DENY");
  assert.equal((await call("/api/state", undefined, {})).status, 403);
  assert.equal((await call("/api/state", undefined, { "x-tg-token": "0".repeat(48) })).status, 403);
  assert.equal((await call("/api/op", { kind: "build" }, {})).status, 403);
  assert.equal((await call("/api/state", undefined, { "x-tg-token": token, origin: "http://evil.example" })).status, 403);
  assert.equal((await call("/api/state", undefined, { "x-tg-token": token, origin: base })).status, 200);
  // a DNS-rebound page reaches the port under its own name
  const { request } = await import("node:http");
  const status = await new Promise<number>((done) => request({ host: "127.0.0.1", port, path: "/", headers: { host: "evil.example" } }, (res) => { res.resume(); done(res.statusCode!); }).end());
  assert.equal(status, 403);
  assert.deepEqual(calls().filter((c) => !c.startsWith("dev stack --json")), [], "none of that started a command");
  assert.equal((await call("/nope")).status, 404);
});

test("state and reads are tg's own JSON; reads are remembered until something changes", async () => {
  const s = await call("/api/state");
  assert.deepEqual(s.json.stack, stack);
  assert.deepEqual([s.json.op, s.json.check, s.json.goggles], [null, null, null]);
  const first = (await call("/api/sources?id=analog")).json.n;
  assert.equal((await call("/api/sources?id=analog")).json.n, first, "the second read did not run tg again");
  assert.notEqual((await call("/api/sources?id=analog&hint=1")).json.n, first);
  assert.equal((await call(`/api/diff?key=analog&ours=${SHA}&theirs=${SHA}`)).status, 200);
  assert.equal((await call(`/api/hint?key=platform&ours=${SHA}&theirs=${SHA}`)).status, 200);
  assert.equal((await call("/api/platform")).status, 200);
  assert.equal((await call("/api/sources?id=../../etc")).status, 404);
  assert.equal((await call(`/api/diff?key=analog&ours=HEAD&theirs=${SHA}`)).status, 404);
});

test("check previews, refresh reports what was kept; progress lines reach the page as plain lines", async () => {
  const check = await op("check");
  assert.deepEqual(check.json.lines, ["$ tg dev stack refresh --dry-run --json", "looking at upstream"]);
  assert.deepEqual([check.json.code, check.json.result.steps[0].result], [0, "pending"]);
  assert.equal((await call("/api/state")).json.check.steps[0].to, "v2");
  const run = await op("refresh");
  assert.deepEqual([run.json.code, run.json.result.steps[0].result, run.json.result.steps[0].detail], [0, "kept", "does not build"], "a step that was kept is a result, not a crash");
  assert.equal((await call("/api/state")).json.check, null);
  assert.deepEqual((await call("/api/op?since=1")).json.op.lines, ["analog: checking v2"]);
});

test("one operation at a time; cancel ends it; choices cannot change under a running one", async () => {
  assert.equal((await call("/api/op", { kind: "build" })).status, 200);
  await sleep(150);
  assert.deepEqual([(await call("/api/op", { kind: "check" })).status, (await call("/api/pick", { id: "analog", choice: { kind: "pr", number: 21 } })).status], [409, 409]);
  assert.deepEqual((await call("/api/op")).json.op.lines, ["$ tg dev build --experimental", "compiling"]);
  await call("/api/cancel", {});
  let o;
  do { await sleep(20); o = (await call("/api/op")).json.op; } while (o.running);
  assert.deepEqual([o.cancelled, o.code, o.lines.at(-1)], [true, 1, "cancelled"]);
  assert.equal((await call("/api/op", { kind: "nope" })).status, 400);
});

test("picks and switches are tg dev stack commands with checked arguments", async () => {
  assert.deepEqual((await call("/api/pick", { id: "analog", choice: { kind: "pr", number: 21 } })).json, { ok: true, message: "analog: pull request #21" });
  const refused = await call("/api/pick", { id: "analog", choice: { kind: "local", path: "/ws/grade" } });
  assert.deepEqual([refused.status, refused.json.error], [400, "/ws/grade holds no mod.json, not analog"]);
  assert.equal((await call("/api/off", { id: "sounds", off: false })).status, 200);
  assert.equal((await call("/api/merge", { id: "analog", on: true })).status, 200);
  for (const bad of [{ id: "Analog; rm -rf", choice: { kind: "release" } }, { id: "analog", choice: { kind: "tag", ref: "v1; x" } }, { id: "analog", choice: { kind: "local", path: "relative" } }, { id: "analog", choice: { kind: "nope" } }])
    assert.equal((await call("/api/pick", bad)).status, 400, JSON.stringify(bad));
});

test("the goggles are touched only by what was clicked: find, review, then exactly the reviewed install", async () => {
  const hardware = () => calls().filter((c) => /goggles|push|install|rollback/.test(c) && !c.startsWith("dev stack"));
  const files = "--bundle=/x/core.zip /x/analog.zip /x/network.zip";
  const dry = `--goggles 3c4d install ${files} --dry-run --json`, yes = `--goggles 3c4d install ${files} --yes`;
  assert.deepEqual(hardware(), [], "nothing reached for the goggles so far");
  assert.equal((await call("/api/op", { kind: "install-review", goggles: "3c4d" })).status, 400, "not before the goggles were found");
  assert.equal((await op("goggles")).json.result.goggles[0].name, "tinkerglass-3c4d");
  assert.equal((await call("/api/op", { kind: "install-review", goggles: "ffff" })).status, 400, "only a pair that was found");
  assert.equal((await call("/api/op", { kind: "install", confirm: "1".repeat(64) })).status, 400, "no install without a review");

  const first = await op("install-review", { goggles: "3c4d" });
  assert.ok(first.json.lines.includes("packing analog"));
  assert.equal((await call("/api/state")).json.pending.confirm, first.json.result.confirm);
  assert.equal((await call("/api/op", { kind: "install", confirm: "1".repeat(64) })).status, 400);
  reviewed("sounds");
  const changed = await op("install", { confirm: first.json.result.confirm });
  assert.deepEqual([changed.json.code, changed.json.lines.at(-1)], [1, "error: the changes are no longer the reviewed ones: review again"]);
  assert.ok(!hardware().includes(yes));

  const second = await op("install-review", { goggles: "3c4d" });
  assert.equal((await op("install", { confirm: second.json.result.confirm })).json.lines.at(-1), "installed and healthy");
  assert.equal((await call("/api/op", { kind: "install", confirm: second.json.result.confirm })).status, 400, "a review is good for one install");
  const back = await op("rollback", { goggles: "3c4d" });
  assert.deepEqual([back.json.code, back.json.lines.at(-1)], [1, "error: nothing to roll back to"]);
  assert.deepEqual(hardware(), ["goggles --json", dry, dry, dry, dry, yes, "--goggles 3c4d rollback"]);
});

test("bump, push and undo name their target and carry the confirmed commit", async () => {
  const bumped = await op("bump", { target: { id: "analog", local: "/ws/grade" } });
  assert.equal(bumped.json.result.bumps[0].result, "bumped");
  const all = await op("bump-all");
  assert.deepEqual([all.json.code, all.json.result.bumps[0].detail], [0, "conflict"]);
  assert.equal((await op("push", { target: { id: "analog", fork: "users/me/grade" }, confirm: SHA })).json.result.message, "pushed");
  assert.equal((await op("push", { target: "platform", confirm: SHA })).json.code, 0);
  assert.equal((await op("undo", { n: 3, confirm: SHA })).json.code, 0);
  assert.equal((await call("/api/op", { kind: "push", target: "platform" })).status, 400, "no push without the commit that was shown");
  assert.equal((await call("/api/op", { kind: "push", target: { id: "analog", fork: "x; y" }, confirm: SHA })).status, 400);
  assert.equal((await call("/api/op", { kind: "bump", target: { id: "analog", local: "relative/path" } })).status, 400);
  assert.ok(!calls().some((c) => c.startsWith("unexpected")));
});

test("the real tg answers a verb's --json as JSON, wherever the flag stands", () => {
  const root = join(import.meta.dirname, "../../..");
  for (const args of [["help", "--json"], ["--json", "help"]]) {
    const said = execFileSync(process.execPath, [join(root, "bin/tg.js"), "dev", "stack", ...args], { cwd: root, encoding: "utf8" });
    assert.equal((JSON.parse(said) as { ok: boolean }).ok, true);
  }
});
