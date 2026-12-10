// The Screen Cast bridge's HTTP listener (bridge/http.c) on loopback, against a fake fan-out:
// http_driver.c prints one line per check group; this asserts them in order.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Reader } from "../web/wire.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = mkdtempSync(join(tmpdir(), "screencast-http-"));
const BIN = join(TMP, "http_driver");

let out: string[] = [];
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread",
    "-I", resolve(HERE, "../../../device/sdk"), "-I", resolve(HERE, "../../../device/lib/usbvideo"),
    "-I", resolve(HERE, "../bridge"), "-o", BIN,
    resolve(HERE, "http_driver.c"), resolve(HERE, "../bridge/net.c")], { stdio: "inherit" });
  out = execFileSync(BIN, { timeout: 60000, env: { ...process.env, TG_RUN_DIR: TMP } }).toString().trim().split("\n");
});
after(() => rmSync(TMP, { recursive: true, force: true }));

test("the endpoints of the plan's table: the two status answers, the codes, the CORS rule and the head limits", () => {
  assert.deepEqual(out.slice(0, 10), [
    "portal: written while the listener is bound, gone after a stop",
    "GET /: the viewer asset",
    "ping: 200 json with the plan's headers and no CORS",
    "api/cast idle: the plan's JSON",
    "api/cast live: the viewers and the USB viewer",
    "Host: the link's address with or without a port; anything else 421",
    "not GET: 405",
    "unknown path: 404",
    "CORS: secure origins echoed with Vary, http origins other than localhost not",
    "a head over http_head_bytes: closed without an answer",
  ]);
});

test("the two streams and the refusals: Annex B with no framing, INFO then DONE, 503, and the listener after garbage", () => {
  assert.deepEqual(out.slice(10), [
    "a head slower than http_head_ms: closed without an answer",
    "cast/stream: INFO with the nonce, the first frame a key frame, DONE at the end",
    "cast/live.h264: Annex B from the first key frame, no record framing",
    "refused: INFO then DONE on the stream, 503 with the reason for raw",
    "20 garbage connections: the listener still serves",
    "done",
  ]);
});

test("the stream's bytes are the wire format the page's Reader parses: INFO first, a key frame first, DONE at the end", () => {
  const bytes = readFileSync(join(TMP, "stream.bin"));
  const reader = new Reader(1234);
  const got = reader.push(new Uint8Array(bytes));
  const info = got[0];
  assert.equal(info?.type, "info");
  assert.deepEqual(info.type === "info" ? [info.info.w, info.info.h, info.info.fps, info.info.version] : [], [1920, 1080, 60, 5]);
  const first = got.find((e) => e.type === "frame");
  assert.ok(first?.type === "frame");
  assert.deepEqual([...first.data.subarray(0, 5)], [0, 0, 0, 1, 0x67]);
  assert.equal(got.at(-1)?.type, "done");
  assert.equal((got.at(-1) as { reason: string }).reason, "the bridge was stopped");
  assert.equal(reader.skipped, 0);
});
