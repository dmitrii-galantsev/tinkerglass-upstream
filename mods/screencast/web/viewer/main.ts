// The phone page: fetch the bridge's HTTP stream, remux its Annex B access units to fMP4 and play
// them with MediaSource, keeping to the live edge and reconnecting by itself.
import { castState, openHttpCast, retrySchedule, type HttpCast } from "../httpcast.ts";
import { annexBToSamples, avcC, codecOfAvcC, initSegment, LEVEL_1080P, mediaSegment, patchAvcCLevel, patchInitLevel, type Sample } from "./fmp4.ts";
import { MsePlayer, NO_MEDIA_SOURCE, sourceKind } from "./mse.ts";
import type { Stat } from "../wire.ts";

/** Frames per fragment; whatever is left goes at the next flush. */
const BATCH_FRAMES = 8;
const FLUSH_MS = 100;

const byId = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;

function text(el: HTMLElement, s: string) {
  if (el.textContent !== s) el.textContent = s;
}

/** One session's fragments: the init segment at the first key frame, then batches. */
export class Fragments {
  private sps: Uint8Array | null = null;
  private pps: Uint8Array | null = null;
  private init: Uint8Array<ArrayBuffer> | null = null;
  private seq = 1;
  private epoch = 0;
  private batch: Sample[] = [];

  private readonly emit: (segment: Uint8Array<ArrayBuffer>) => void;
  private readonly w: number;
  private readonly h: number;
  private readonly durUs: number;

  constructor(emit: (segment: Uint8Array<ArrayBuffer>) => void, info: { w: number; h: number; fps: number }) {
    this.emit = emit;
    this.w = info.w || 1920;
    this.h = info.h || 1080;
    this.durUs = info.fps > 0 ? 1e6 / info.fps : 1e6 / 30;
  }

  /** A key frame before the init segment starts one; SPS and PPS are the first ones seen. */
  push(data: Uint8Array, ptsUs: number): void {
    const conv = annexBToSamples([{ data, ptsUs }]);
    const sample = conv.samples[0];
    if (!sample) return;
    if (conv.sps && conv.pps) { this.sps = conv.sps; this.pps = conv.pps; }
    if (!this.init) {
      if (!sample.key || !this.sps || !this.pps) return;
      this.init = initSegment({ sps: this.sps, pps: this.pps, w: this.w, h: this.h });
      this.epoch = ptsUs;
      this.emit(this.init);
    }
    this.batch.push(sample);
    if (this.batch.length >= BATCH_FRAMES) this.flush();
  }

  flush(): void {
    if (!this.init || !this.batch.length) return;
    this.emit(mediaSegment(this.batch, this.seq++, { epochUs: this.epoch, defaultDurUs: this.durUs }));
    this.batch = [];
  }

  get codec(): string | null {
    const c = this.init && avcC(this.init);
    return c ? codecOfAvcC(c) : null;
  }

  get loweredCodec(): string | null {
    const c = this.init && avcC(this.init);
    return c ? codecOfAvcC(patchAvcCLevel(c, LEVEL_1080P)) : null;
  }

  get loweredInit(): Uint8Array<ArrayBuffer> | null {
    return this.init ? patchInitLevel(this.init, LEVEL_1080P) : null;
  }
}

/** Appends fragments in order once the MediaSource is open; opens at the first init segment. */
class Sink {
  private player: MsePlayer | null = null;
  private pending: Uint8Array<ArrayBuffer>[] = [];
  private opening = false;
  private closed = false;
  private started = false;
  private readonly video: HTMLVideoElement;
  private readonly onPlaying: () => void;

  constructor(video: HTMLVideoElement, onPlaying: () => void) {
    this.video = video;
    this.onPlaying = onPlaying;
  }

  push(segment: Uint8Array<ArrayBuffer>): void {
    if (this.closed) return;
    this.pending.push(segment);
    void this.pump();
  }

  private async pump(): Promise<void> {
    if (this.closed || this.opening) return;
    if (!this.player) {
      const head = this.pending[0];
      const c = head && avcC(head);
      if (!head || !c) return;              // a sample before the init segment cannot start a decoder
      this.opening = true;
      const player = new MsePlayer(this.video, { playing: () => this.eventsPlaying() });
      const codec = codecOfAvcC(c);
      try {
        await player.open(codec);
      } catch {
        const lowered = codecOfAvcC(patchAvcCLevel(c, LEVEL_1080P));
        try {
          await player.open(lowered);
          this.pending[0] = patchInitLevel(head, LEVEL_1080P);
        } catch {
          this.closed = true;
          this.opening = false;
          return;
        }
      }
      this.player = player;
      this.opening = false;
    }
    while (this.pending.length && this.player) this.player.push(this.pending.shift()!);
  }

  private eventsPlaying(): void {
    if (this.started) return;
    this.started = true;
    this.onPlaying();
  }

  close(): void {
    this.closed = true;
    this.pending = [];
    this.player?.close();
    this.player = null;
  }
}

export function main(): void {
  const video = byId<HTMLVideoElement>("video");
  const chip = byId("chip");
  const statLine = byId("stat");
  const setChip = (state: "waiting" | "live" | "ended", words: string) => { chip.dataset.state = state; text(chip, words); };

  if (sourceKind() === null) { setChip("ended", NO_MEDIA_SOURCE); return; }

  video.addEventListener("click", () => {
    if (document.fullscreenElement) void document.exitFullscreen();
    else void video.requestFullscreen?.().catch(() => {});
  });

  let visible = true;
  const showStat = (s: Stat) => text(statLine, `${((s.bytes * 8) / 1e6 / (s.intervalMs / 1000)).toFixed(1)} Mbit/s`);

  /** Plays one stream to its end; resolves with why. */
  const play = async (cast: HttpCast): Promise<string> => {
    const sink = new Sink(video, () => setChip("live", "live"));
    const frags = new Fragments((s) => sink.push(s), cast.info);
    cast.onFrame = (data, ptsUs) => frags.push(data, ptsUs);
    const flush = setInterval(() => frags.flush(), FLUSH_MS);
    try {
      return await cast.ended;
    } finally {
      clearInterval(flush);
      sink.close();
    }
  };

  const run = async (): Promise<void> => {
    let attempt = 0;
    while (visible) {
      setChip("waiting", attempt ? "reconnecting" : "connecting");
      try {
        const cast = await openHttpCast({ onStat: showStat });
        const why = await play(cast);
        setChip("ended", why);
        attempt = 0;
      } catch (e) {
        setChip("ended", (e as Error).message);
      }
      if (!visible) break;
      const wait = retrySchedule(attempt++);
      setChip("waiting", `again in ${Math.round(wait / 1000)} s`);
      const until = performance.now() + wait;
      let polled = 0;
      while (visible && performance.now() < until) {
        await new Promise((ok) => setTimeout(ok, 250));
        if (performance.now() - polled < 2000) continue;
        polled = performance.now();
        // something to play ends the wait: the bridge is live again
        if (await castState().then((s) => s.state === "live").catch(() => false)) break;
      }
    }
  };

  document.addEventListener("visibilitychange", () => {
    visible = document.visibilityState !== "hidden";
  });
  void run();
}

if (typeof document !== "undefined" && document.getElementById("video")) main();
