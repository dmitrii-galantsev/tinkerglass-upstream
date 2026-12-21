// The /screen page's two stream picks, kept in localStorage: the codec (Auto, JPEG, H.264) and the frame rate
// (30, 60). It mirrors the Screen Cast viewer page (mods/screencast web/viewer/prefs.ts, same keys): Auto and
// an unpicked rate leave the page's own choice on (H.264 where WebCodecs decodes it, 60 fps); a picked codec
// is sent with pick=1 so the bridge moves its source to it.
export type CodecPick = "auto" | "jpeg" | "h264";
export type Fps = 30 | 60;
export interface Picks { codec: CodecPick; fps: Fps | null }

export const CODEC_KEY = "tg.screencast.codec";
export const FPS_KEY = "tg.screencast.fps";

type Store = Pick<Storage, "getItem" | "setItem" | "removeItem">;

export function loadPicks(store: Store | null): Picks {
  const picks: Picks = { codec: "auto", fps: null };
  if (!store) return picks;
  const codec = store.getItem(CODEC_KEY);
  if (codec === "jpeg" || codec === "h264") picks.codec = codec;
  const fps = store.getItem(FPS_KEY);
  if (fps === "30") picks.fps = 30;
  if (fps === "60") picks.fps = 60;
  return picks;
}

export function savePicks(store: Store | null, p: Picks): void {
  if (!store) return;
  if (p.codec === "auto") store.removeItem(CODEC_KEY);
  else store.setItem(CODEC_KEY, p.codec);
  if (p.fps === null) store.removeItem(FPS_KEY);
  else store.setItem(FPS_KEY, String(p.fps));
}

/** What to ask the bridge for: the picks where made, else the page's own choice (`h264Ok`: WebCodecs decodes H.264). */
export function streamRequest(p: Picks, h264Ok: boolean): { codec: "jpeg" | "h264"; pick: boolean; fps: Fps } {
  const auto = h264Ok ? "h264" : "jpeg";
  return p.codec === "auto" ? { codec: auto, pick: false, fps: p.fps ?? 60 } : { codec: p.codec, pick: true, fps: p.fps ?? 60 };
}

/** localStorage, or null where the page may not use it (storage off) */
export function picksStore(): Store | null {
  try {
    const s = globalThis.localStorage;
    s.getItem(CODEC_KEY);
    return s;
  } catch {
    return null;
  }
}
