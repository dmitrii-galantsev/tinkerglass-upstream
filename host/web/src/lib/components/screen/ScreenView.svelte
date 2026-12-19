<script lang="ts">
  // The main element of /screen: Screen Cast's shared H.264 session (session.ts) over USB or the
  // network, with a terse state and fps/latency bar and fullscreen.
  import { onDestroy, onMount } from "svelte";
  import type { PanelClient } from "#tg/panel";
  import Icon from "../Icon.svelte";
  import { canDecodeH264, H264_UNSUPPORTED } from "../../../../../../mods/screencast/web/player.ts";
  import { CastSession, type SessionState } from "../../../../../../mods/screencast/web/session.ts";

  type Source =
    | { kind: "usb"; client: PanelClient }
    | { kind: "lan"; base: string }
    | { kind: "demo"; frame: string; w: number; h: number; fps: number; latencyMs: number };

  let { source, autostart = true }: { source: Source; autostart?: boolean } = $props();

  const ok = canDecodeH264();
  let canvas: HTMLCanvasElement | undefined = $state();
  let frameEl: HTMLDivElement | undefined = $state();
  let view = $state<SessionState>({
    ok, starting: false, running: false, info: null, note: ok ? "" : H264_UNSUPPORTED, snap: null,
  });
  let full = $state(false);
  let demoReady = $state(false);
  let session: CastSession | null = null;
  let destroyed = false;

  function onFullscreenChange() {
    full = document.fullscreenElement === frameEl;
  }

  async function toggleFullscreen() {
    if (!frameEl) return;
    try {
      if (document.fullscreenElement === frameEl) await document.exitFullscreen();
      else await frameEl.requestFullscreen();
    } catch { /* fullscreen may be blocked or unavailable */ }
  }

  onMount(() => {
    document.addEventListener("fullscreenchange", onFullscreenChange);
    if (source.kind === "demo") {
      const c = canvas;
      if (c) {
        c.width = source.w;
        c.height = source.h;
        const img = new Image();
        img.onload = () => {
          if (destroyed) return;
          c.getContext("2d")?.drawImage(img, 0, 0, source.w, source.h);
          demoReady = true;
        };
        img.src = source.frame;
      }
      return;
    }
    const transport = source.kind === "lan" ? { kind: "lan" as const, base: source.base } : { kind: "usb" as const, client: source.client };
    session = new CastSession(transport, {
      getCanvas: () => canvas,
      onChange: (state) => { if (!destroyed) view = state; },
      log: (line) => console.info(`screencast: ${line}`),
    });
    view = session.state;
    if (autostart && view.ok) void session.start();
  });

  onDestroy(() => {
    destroyed = true;
    document.removeEventListener("fullscreenchange", onFullscreenChange);
    void session?.dispose();
    if (source.kind === "usb") source.client.close();
  });

  const phase = $derived.by(() => {
    if (source.kind === "demo") return "live";
    if (view.starting) return "connecting";
    if (view.running && view.snap) {
      if (view.snap.state === "live" || view.snap.state === "waiting" || view.snap.state === "stalled") return view.snap.state;
      return "connecting";
    }
    if (view.note) return "ended";
    return view.ok ? "idle" : "ended";
  });
  const tone = $derived(phase === "live" ? "ok" : phase === "connecting" ? "accent" : phase === "waiting" ? "warn" :
    phase === "stalled" ? "bad" : phase === "ended" && view.note ? "bad" : "idle");
  const label = $derived(phase === "live" ? "Live" : phase === "connecting" ? "Connecting" : phase === "waiting" ? "Waiting" :
    phase === "stalled" ? "Stalled" : phase === "ended" ? "Off" : "Ready");
  const detail = $derived(source.kind === "demo" ? "" : view.note || view.snap?.detail || "");
  const stats = $derived.by(() => {
    if (source.kind === "demo") return { fps: source.fps as number | null, ms: source.latencyMs as number | null, w: source.w as number | null, h: source.h as number | null };
    const snap = view.snap;
    if (!view.running || !snap || snap.state !== "live") return null;
    const n = snap.now;
    const fps = n ? (n.shownFps > 0 ? n.shownFps : n.fps) : null;
    const ms = n?.shownMs ?? n?.linkMs ?? snap.rttMs;
    return { fps, ms, w: snap.info?.w ?? null, h: snap.info?.h ?? null };
  });
  const ratio = $derived.by(() => {
    const w = source.kind === "demo" ? source.w : view.info?.w;
    const ht = source.kind === "demo" ? source.h : view.info?.h;
    return w && ht ? `${w} / ${ht}` : "16 / 9";
  });
  const aspect = $derived.by(() => {
    const w = source.kind === "demo" ? source.w : view.info?.w;
    const ht = source.kind === "demo" ? source.h : view.info?.h;
    return w && ht ? w / ht : 16 / 9;
  });
</script>

<div class="frame" class:full bind:this={frameEl} style:--ratio={ratio} style:--ar={aspect}>
  <div class="bar">
    <span class="pill {tone}">{label}</span>
    <span class="src">{source.kind === "demo" ? "Demo" : source.kind === "usb" ? "USB" : "Network"}</span>
    {#if stats}
      <span class="stats mono">
        {#if stats.fps !== null}<span>{stats.fps.toFixed(1)} fps</span>{/if}
        {#if stats.ms !== null}<span>{Math.round(stats.ms)} ms</span>{/if}
        {#if stats.w && stats.h}<span>{stats.w}×{stats.h}</span>{/if}
      </span>
    {:else if detail}
      <span class="detail" title={detail}>{detail}</span>
    {/if}
    <span class="grow"></span>
    {#if source.kind !== "demo" && view.running}
      <button class="act" type="button" onclick={() => void session?.stop()} title="Stop the stream" aria-label="Stop the stream">
        <Icon name="stop" size={15} /><span class="stop-lbl">Stop</span>
      </button>
    {/if}
    <button class="act icon" type="button" onclick={() => void toggleFullscreen()} title={full ? "Exit fullscreen" : "Fullscreen"} aria-label={full ? "Exit fullscreen" : "Fullscreen"}>
      {#if full}
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 4v5H4M15 4v5h5M9 20v-5H4M15 20v-5h5" /></svg>
      {:else}
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5" /></svg>
      {/if}
    </button>
  </div>
  <div class="viewport">
    <canvas bind:this={canvas} class:shown={(source.kind === "demo" && demoReady) || view.running} aria-label="The goggles' screen">The goggles' screen</canvas>
    {#if source.kind !== "demo" && !view.running}
      <div class="overlay">
        {#if view.starting}
          <span class="spin" aria-hidden="true"><Icon name="refresh" size={24} /></span>
          <p class="small">Connecting…</p>
        {:else if !view.ok}
          <p class="small">{H264_UNSUPPORTED}</p>
        {:else}
          <span class="ico" aria-hidden="true"><Icon name="cast" size={28} /></span>
          {#if view.note}<p class="small fault" role="alert">{view.note}</p>{/if}
          <button class="primary" type="button" onclick={() => void session?.start()}>
            {view.note ? "Try again" : source.kind === "usb" ? "Watch over USB" : "Watch over network"}
          </button>
        {/if}
      </div>
    {/if}
  </div>
</div>

<style>
  /* the frame is as wide as its picture may be: the page's --ph (the picture's height) times the picture's shape, so the
     picture grows with the screen up to the height that is left and never sits in a black box */
  .frame {
    --barw: 0px; width: min(100%, calc(var(--ph, 4000px) * var(--ar, 1.778) + var(--barw))); margin-inline: auto;
    background: var(--surface); border: 1px solid var(--line); border-radius: var(--r); overflow: hidden;
    box-shadow: var(--shadow), inset 0 1px 0 rgb(255 255 255 / 0.05); display: flex; flex-direction: column; min-width: 0;
  }
  .bar { display: flex; flex: none; align-items: center; gap: 10px; padding: 7px 10px 7px 14px; border-bottom: 1px solid var(--line); min-height: 50px; flex-wrap: wrap; }
  .src { font: 650 13px/1 var(--f-ui); letter-spacing: 0.06em; text-transform: uppercase; color: var(--muted); }
  .stats { display: inline-flex; flex-wrap: wrap; align-items: center; gap: 4px 8px; color: var(--muted); font-size: 14px; margin-left: 2px; }
  .stats > span + span::before { content: "·"; margin-right: 8px; color: var(--line-strong); }
  .detail { font-size: 14px; color: var(--muted); min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 34ch; }
  .grow { flex: 1; }
  .act {
    min-height: 40px; padding: 0 12px; font-size: 15px; border-radius: 8px; gap: 6px;
    background: transparent; border-color: var(--line-strong); color: var(--muted);
  }
  .act:hover:not(:disabled) { color: var(--accent); border-color: var(--accent); }
  .act.icon { padding: 0 9px; }
  .act :global(svg), .act svg { width: 18px; height: 18px; }
  .act svg { fill: none; stroke: currentColor; stroke-width: 2; stroke-linecap: round; stroke-linejoin: round; }
  .viewport {
    position: relative; background: #000; width: 100%; aspect-ratio: var(--ratio, 16 / 9);
    display: flex; align-items: center; justify-content: center; overflow: hidden;
  }
  canvas { display: block; width: 100%; height: 100%; object-fit: contain; background: #000; opacity: 0; transition: opacity 0.15s; }
  canvas.shown { opacity: 1; }
  .overlay {
    position: absolute; inset: 0; display: grid; place-content: center; justify-items: center; gap: 12px; padding: 20px; text-align: center;
    background: radial-gradient(circle at 50% 40%, #102a2e, #071214 78%); color: #e4f0f0;
  }
  .overlay p { margin: 0; max-width: 48ch; color: #cfe0e0; }
  .fault { color: #ffd0c2 !important; }
  .ico {
    width: 54px; height: 54px; border-radius: 50%; display: grid; place-items: center;
    background: rgb(255 255 255 / 0.07); border: 1px solid rgb(255 255 255 / 0.14); color: #7fd9cf;
  }
  .spin { display: inline-flex; color: #7fd9cf; animation: spin 1.1s linear infinite; }
  @keyframes spin { to { transform: rotate(360deg); } }
  .frame:fullscreen { width: 100vw; height: 100vh; border: 0; border-radius: 0; background: #000; display: flex; flex-direction: column; }
  .frame:fullscreen .viewport { flex: 1; width: 100%; aspect-ratio: auto; max-height: none; min-height: 0; }
  .frame:fullscreen .bar { background: #0b1416; border-bottom-color: #1f3034; flex-direction: row; }
  .frame:fullscreen .bar .src, .frame:fullscreen .bar .stats, .frame:fullscreen .bar .detail { color: #91a6a8; }
  .frame:fullscreen .bar .act { color: #c4d6d6; border-color: #35494d; }
  @media (max-width: 600px) {
    .bar {
      display: grid; grid-template-columns: auto auto minmax(0, 1fr) auto auto; gap: 6px 8px; padding: 7px 8px 7px 12px; height: max-content;
    }
    .pill { grid-column: 1; grid-row: 1; }
    .src { grid-column: 2; grid-row: 1; }
    .grow { grid-column: 3; grid-row: 1; }
    .act { grid-column: 4; grid-row: 1; min-width: 44px; min-height: 44px; padding: 0; }
    .act.icon { grid-column: 5; }
    .stats, .detail { grid-column: 1 / -1; grid-row: 2; max-width: none; }
    .stop-lbl { display: none; }
  }
  @media (pointer: coarse) { .act { min-width: 44px; min-height: 44px; } .stop-lbl { display: none; } .src { font-size: 14px; } }
  /* a phone on its side: the bar becomes a strip beside the picture, which then has the whole height */
  @media (orientation: landscape) and (max-height: 520px) {
    .frame:not(:fullscreen) { --barw: 56px; display: grid; grid-template-columns: minmax(0, 1fr) var(--barw); margin-inline: 0; }
    .frame:not(:fullscreen) .viewport { grid-column: 1; grid-row: 1; }
    .frame:not(:fullscreen) .bar {
      grid-column: 2; grid-row: 1; flex-direction: column; flex-wrap: nowrap; align-items: center; justify-content: flex-start; gap: 6px;
      padding: 6px 4px; border-bottom: 0; border-left: 1px solid var(--line); display: flex; min-height: 0; height: auto;
    }
    .frame:not(:fullscreen) .bar .src, .frame:not(:fullscreen) .bar .stats, .frame:not(:fullscreen) .bar .detail, .frame:not(:fullscreen) .bar .grow { display: none; }
    .frame:not(:fullscreen) .bar .pill { padding: 3px 7px; font-size: 14px; }
    .frame:not(:fullscreen) .bar .act { width: 44px; min-width: 44px; padding: 0; grid-column: auto; grid-row: auto; }
  }
</style>
