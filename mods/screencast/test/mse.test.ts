// The live edge and the reconnect: the playhead with a fake clock, and a session that asks again
// with backoff after the bridge dropped it, resuming at a key frame.
import assert from "node:assert/strict";
import { test } from "node:test";
import { openHttpCast, pingDevice, castState, retrySchedule } from "../web/httpcast.ts";
import { splitAnnexB } from "../web/h264.ts";
import { edgeAction, KEEP_BEHIND_S, LIVE_SPEED, LiveEdge, SEEK_AHEAD_S } from "../web/viewer/mse.ts";
import { startViewerServer } from "./viewer_server.ts";

/** A player whose clock, rate, seeks and trims the test drives. */
function fakePlayer(start = 0) {
  let time = start;
  const seeks: number[] = [];
  const trims: { from: number; to: number }[] = [];
  let rate = 1;
  let ranges = [{ start: 0, end: 0 }];
  let clock = 0;
  const edge = new LiveEdge({
    currentTime: () => time,
    buffered: () => ranges,
    setRate: (r) => { rate = r; },
    seek: (t) => { seeks.push(t); time = t; },
    trim: (from, to) => { trims.push({ from, to }); ranges = [{ start: to, end: ranges[0].end }]; },
  }, () => clock);
  return {
    edge,
    seeks, trims,
    get rate() { return rate; },
    set time(t: number) { time = t; },
    get time() { return time; },
    set buffered(r: { start: number; end: number }[]) { ranges = r; },
    tick(ms = 1000) { clock += ms; return edge.tick(); },
  };
}

test("a 2 s backlog jumps to the edge", () => {
  const p = fakePlayer(10);
  p.buffered = [{ start: 0, end: 12 }];
  const a = p.tick();
  assert.ok(a.seekTo !== null);
  assert.ok(Math.abs(a.seekTo! - 11.85) < 0.01, `seek to ${a.seekTo}`);
  assert.equal(p.seeks.length, 1, "a playhead ahead by less is not seeked again");
  p.tick(100);
  assert.equal(p.seeks.length, 1);
});

test("a 0.4 s lead plays a little faster and a small one does not", () => {
  assert.equal(edgeAction({ currentTime: 10, bufferedStart: 9, bufferedEnd: 10.4 }).rate, LIVE_SPEED);
  assert.equal(edgeAction({ currentTime: 10, bufferedStart: 9, bufferedEnd: 10.2 }).rate, 1);
  assert.equal(edgeAction({ currentTime: 10, bufferedStart: 9, bufferedEnd: 10.4 }).seekTo, null);
});

test("the playhead never seeks backwards", () => {
  // a stale buffered range and a playhead past it: no seek
  const a = edgeAction({ currentTime: 20, bufferedStart: 1, bufferedEnd: 12 });
  assert.equal(a.seekTo, null);
  assert.equal(a.rate, 1);
  assert.ok(SEEK_AHEAD_S > 0);
});

test("buffer older than 5 s is trimmed and a fresh one is not", () => {
  const old = edgeAction({ currentTime: 10, bufferedStart: 10 - KEEP_BEHIND_S - 2, bufferedEnd: 10.1 });
  assert.ok(old.trim);
  assert.equal(old.trim!.to, 9);
  assert.equal(edgeAction({ currentTime: 10, bufferedStart: 7, bufferedEnd: 10.1 }).trim, null);
});

test("a seek is not repeated within half a second", () => {
  const p = fakePlayer(10);
  p.buffered = [{ start: 0, end: 12 }];
  p.tick(0);
  assert.equal(p.seeks.length, 1);
  p.buffered = [{ start: 11.9, end: 14 }];
  p.tick(200);
  assert.equal(p.seeks.length, 1, "too soon");
  p.tick(600);
  assert.equal(p.seeks.length, 2, "after the pause");
});

test("the reconnect delays start at 1 s and stop growing at 5 s", () => {
  assert.deepEqual([0, 1, 2, 3, 4, 6].map(retrySchedule), [1000, 2000, 4000, 5000, 5000, 5000]);
});

test("a dropped stream ends, and the next session resumes at a key frame", async () => {
  const server = await startViewerServer({ fps: 60 });
  try {
    assert.equal(await pingDevice(server.url).then((p) => p.t > 0), true, "/api/ping answers");
    const state = await castState(server.url);
    assert.equal(state.state, "live");
    assert.equal(state.stream, "/cast/stream");

    const first = await openHttpCast({ base: server.url, nonce: 11 });
    assert.equal(first.info.w, 1920);
    await first.stop("test");
    assert.ok(server.requests.some((r) => r.includes("/api/ping")));

    // a bridge that dies after 40 frames
    const dying = await startViewerServer({ fps: 60, dropAfter: 40 });
    try {
      const cast = await openHttpCast({ base: dying.url, nonce: 12 });
      const frames: { key: boolean; pts: number }[] = [];
      cast.onFrame = (data, ptsUs) => frames.push({ key: splitAnnexB(data).some((n) => n.type === 5), pts: ptsUs });
      const why = await cast.ended;
      assert.match(why, /stream ended|read|terminated|ECONNRESET|aborted/i);
      assert.ok(frames.length >= 39, `${frames.length} frames before the drop`);
      assert.equal(frames[0].key, true, "the first frame of a session is a key frame");
      assert.equal(dying.drops, 1);

      // the page asks again with its backoff and starts over at a key frame
      await new Promise((ok) => setTimeout(ok, retrySchedule(0) / 10));
      const again = await openHttpCast({ base: dying.url, nonce: 13 });
      const second: boolean[] = [];
      again.onFrame = (data) => second.push(splitAnnexB(data).some((n) => n.type === 5));
      await new Promise((ok) => setTimeout(ok, 120));
      assert.equal(second[0], true, "the resumed session starts at a key frame");
      await again.stop("test");
    } finally {
      await dying.close();
    }
  } finally {
    await server.close();
  }
});
