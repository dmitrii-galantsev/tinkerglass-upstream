// One session's fragments: the init segment at the first key frame, then batches of samples.
// The newest sample of a batch is held back until the next one is stamped, so every duration is
// the real gap and consecutive fragments leave neither a hole nor an overlap in the buffer.
import { annexBToSamples, avcC, codecOfAvcC, initSegment, LEVEL_1080P, mediaSegment, patchAvcCLevel, patchInitLevel, type Sample } from "./fmp4.ts";

/** Samples per fragment; whatever is left goes at the next flush. */
export const BATCH_FRAMES = 8;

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

  /** Bridge stamp (µs) of media time 0; null before the first key frame. */
  get epochUs(): number | null { return this.init ? this.epoch : null; }

  /** The init segment is out and fragments follow. */
  get started(): boolean { return this.init !== null; }

  /** A key frame before the init segment starts one; SPS and PPS are the first ones seen. */
  push(data: Uint8Array, ptsUs: number): void {
    const conv = annexBToSamples([{ data, ptsUs }]);
    const sample = conv.samples[0];
    if (!sample) return;
    if (conv.sps && conv.pps && !this.sps) { this.sps = conv.sps; this.pps = conv.pps; }
    if (!this.init) {
      if (!sample.key || !this.sps || !this.pps) return;
      this.init = initSegment({ sps: this.sps, pps: this.pps, w: this.w, h: this.h });
      this.epoch = ptsUs;
      this.emit(this.init);
    }
    const last = this.batch[this.batch.length - 1];
    if (last) last.durUs = Math.max(1, ptsUs - last.ptsUs);
    this.batch.push(sample);
    if (this.batch.length > BATCH_FRAMES) this.flush();
  }

  /** Emits every sample whose duration is known and keeps the newest. */
  flush(): void {
    if (!this.init || this.batch.length < 2) return;
    const held = this.batch.pop()!;
    this.emit(mediaSegment(this.batch, this.seq++, { epochUs: this.epoch, defaultDurUs: this.durUs }));
    this.batch = [held];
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
