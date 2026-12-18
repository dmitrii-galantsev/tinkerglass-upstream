// tg dev stack gui's server with a stand-in tg: who may call it, one operation at a time, cancel,
// and that the goggles commands are exactly the ones a click asked for, with the confirmation the
// preview gave. No real tg, git, gh or adb runs here.
import assert from "node:assert/strict";
import { chmodSync, existsSync, readFileSync, writeFileSync } from "node:fs";
import type { Server } from "node:http";
import type { AddressInfo } from "node:net";
import { join } from "node:path";
import { after, test } from "node:test";
import { setTimeout as sleep } from "node:timers/promises";
import { tmpDir } from "../../leftovers.ts";
import { gui } from "../src/stack-gui.ts";

const dir = tmpDir("stackgui-"), log = join(dir, "tg.log");
const C1 = "1".repeat(64), C2 = "2".repeat(64), SHA = "a".repeat(40);
const stack = { ok: true, branch: "b", head: SHA, mods: [{ id: "analog", off: false }, { id: "network", off: false }, { id: "sounds", off: true }], bumps: [] };
writeFileSync(join(dir, "tg"), `#!/bin/sh
echo "$*" >> ${log}
case "$*" in
  "dev stack --json") echo '${JSON.stringify(stack)}';;
  "dev stack refresh --dry-run --json") echo '{"log":"looking at upstream"}'; echo '{"ok":true,"steps":[{"what":"mod analog","result":"pending","from":"v1","to":"v2"}]}';;
  "dev stack refresh --json") echo '{"log":"analog: checking v2"}'; echo '{"ok":false,"steps":[{"what":"mod analog","result":"kept","from":"v1","to":"v2","detail":"does not build"}]}'; exit 1;;
  "goggles --json") echo '{"ok":true,"goggles":[{"id":"a431","transportId":"7","name":"tinkerglass-a431","version":"0.5.0"}]}';;
  "--goggles a431 dev push analog network --preview --json") echo '{"ok":true,"preview":true,"confirm":"${C1}","changes":[{"action":"update","id":"analog"}],"warnings":[]}';;
  "--goggles a431 dev push analog network --confirm=${C1}") echo "uploading"; echo "running from RAM and healthy";;
  "dev stack pack --json") echo '{"log":"packing analog"}'; echo '{"ok":true,"core":"/x/core.zip","mods":[{"id":"analog","zip":"/x/analog.zip"},{"id":"network","zip":"/x/network.zip"}]}';;
  "--goggles a431 mod plan --bundle=/x/core.zip /x/analog.zip /x/network.zip --json") echo '{"ok":true,"preview":true,"confirm":"${C2}","changes":[],"warnings":["w"],"bootStart":true}';;
  "--goggles a431 mod apply --bundle=/x/core.zip /x/analog.zip /x/network.zip --confirm=${C2}") echo "installed and healthy";;
  "--goggles a431 dev push --undo") echo "temporary install ended";;
  "--goggles a431 rollback") echo '{"ok":false,"error":"nothing to roll back to"}'; exit 1;;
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

test("the goggles are touched only by what was clicked: find, preview, then exactly the previewed plan", async () => {
  const hardware = () => calls().filter((c) => /goggles|push|mod plan|mod apply|rollback/.test(c) && !c.startsWith("dev stack"));
  assert.deepEqual(hardware(), [], "nothing reached for the goggles so far");
  assert.equal((await call("/api/op", { kind: "try-preview", goggles: "a431" })).status, 400, "not before the goggles were found");
  assert.equal((await op("goggles")).json.result.goggles[0].name, "tinkerglass-a431");
  assert.equal((await call("/api/op", { kind: "try-preview", goggles: "ffff" })).status, 400, "only a pair that was found");
  assert.equal((await call("/api/op", { kind: "try", confirm: C1 })).status, 400, "no try without a preview");

  const preview = await op("try-preview", { goggles: "a431" });
  assert.equal(preview.json.result.confirm, C1);
  assert.deepEqual((await call("/api/state")).json.pending.try.mods, ["analog", "network"], "the mod switched off is left out");
  assert.equal((await call("/api/op", { kind: "try", confirm: C2 })).status, 400);
  const tried = await op("try", { confirm: C1 });
  assert.deepEqual([tried.json.code, tried.json.lines.at(-1)], [0, "running from RAM and healthy"]);
  assert.equal((await call("/api/op", { kind: "try", confirm: C1 })).status, 400, "a preview is good for one try");

  const plan = await op("install-plan", { goggles: "a431" });
  assert.deepEqual([plan.json.result.confirm, plan.json.lines.includes("packing analog")], [C2, true]);
  assert.equal((await call("/api/op", { kind: "install", confirm: C1 })).status, 400);
  assert.equal((await op("install", { confirm: C2 })).json.lines.at(-1), "installed and healthy");
  assert.equal((await op("end-try", { goggles: "a431" })).json.code, 0);
  const back = await op("rollback", { goggles: "a431" });
  assert.deepEqual([back.json.code, back.json.lines.at(-1)], [1, "error: nothing to roll back to"]);

  assert.deepEqual(hardware(), ["goggles --json", "--goggles a431 dev push analog network --preview --json", `--goggles a431 dev push analog network --confirm=${C1}`,
    "--goggles a431 mod plan --bundle=/x/core.zip /x/analog.zip /x/network.zip --json", `--goggles a431 mod apply --bundle=/x/core.zip /x/analog.zip /x/network.zip --confirm=${C2}`,
    "--goggles a431 dev push --undo", "--goggles a431 rollback"]);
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
