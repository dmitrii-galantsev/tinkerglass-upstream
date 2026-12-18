<script lang="ts">
  // The main element of /screen: Screen Cast's H.264 player (player.ts, cast.ts, httpcast.ts,
  // health.ts) over USB or the network, with a terse state and fps/latency bar and fullscreen.
  import { onDestroy, onMount } from "svelte";
  import type { PanelClient } from "#tg/panel";
  import Icon from "../Icon.svelte";
  import type { Cast } from "../../../../../../mods/screencast/web/cast.ts";
  import { accessUnit } from "../../../../../../mods/screencast/web/h264.ts";
  import { Health, type Snapshot } from "../../../../../../mods/screencast/web/health.ts";
  import { openHttpCast, type HttpCast } from "../../../../../../mods/screencast/web/httpcast.ts";
  import { startPanelCast } from "../../../../../../mods/screencast/web/panel-cast.ts";
  import { canDecodeH264, H264_UNSUPPORTED, H264Player } from "../../../../../../mods/screencast/web/player.ts";
  import type { Info } from "../../../../../../mods/screencast/web/wire.ts";

  type Source =
    | { kind: "usb"; client: PanelClient }
    | { kind: "lan"; base: string }
    | { kind: "demo"; frame: string; w: number; h: number; fps: number; latencyMs: number };

  let { source, autostart = true }: { source: Source; autostart?: boolean } = $props();

  const ok = canDecodeH264();
  let canvas: HTMLCanvasElement | undefined = $state();
  let frameEl: HTMLDivElement | undefined = $state();
  let snap = $state<Snapshot | null>(null);
  let info = $state<Info | null>(null);
  let starting = $state(false);
  let running = $state(false);
  let note = $state("");
  let full = $state(false);
  let demoReady = $state(false);

  const h = new Health(true);
  let player: H264Player | null = null;
  let cast: Cast | null = null;
  let http: HttpCast | null = null;
  let pending: AbortController | null = null;
  let tick: ReturnType<typeof setInterval> | undefined;
  let attempt = 0;
  let destroyed = false;

  function refresh() {
    if (player) h.decodeQueue(player.queue);
    snap = h.snapshot();
  }

  async function start() {
    if (starting || running || source.kind === "demo") return;
    note = "";
    if (!ok) { note = H264_UNSUPPORTED; return; }
    const my = ++attempt;
    starting = true;
    h.reset();
    refresh();
    const ac = new AbortController();
    pending = ac;
    const p = new H264Player(canvas!, (why) => {
      if (destroyed || my !== attempt) return;
      void stop(why, why);
    }, {
      shown: (ptsUs) => { if (my === attempt) h.shown(ptsUs); },
      skipped: () => { if (my === attempt) h.skipped(); },
    });
    player = p;
    try {
      if (source.kind === "lan") {
        const started = await openHttpCast({
          base: source.base,
          init: { targetAddressSpace: "local" },
          signal: ac.signal,
          onFrame: (data, ptsUs) => {
            if (my !== attempt || destroyed) return;
            h.rx(data.length);
            const au = accessUnit(data);
            h.frame(data.length, au.key, ptsUs);
            void p.push(data, ptsUs, au);
          },
          onStat: (stat) => { if (my === attempt) h.stat(stat); },
        });
        if (destroyed || my !== attempt) { await started.stop("page left"); return; }
        http = started;
        h.start(started.info);
        info = started.info;
        running = true;
        void started.ended.then((why) => {
          if (destroyed || my !== attempt) return;
          note = why;
          http = null; running = false; info = null; p.close(); if (player === p) player = null; refresh();
        });
      } else {
        const started = await startPanelCast({
          client: source.client, health: h, want: { format: "h264" },
          onFrame: (data, _i, ptsUs, au) => {
            if (my !== attempt || destroyed) return;
            void p.push(data, ptsUs, au ?? accessUnit(data));
          },
          onLog: (line) => console.info(`screencast: ${line}`),
          signal: ac.signal,
        });
        if (destroyed || my !== attempt) { await started.stop("page left"); return; }
        cast = started;
        h.start(started.info);
        info = started.info;
        running = true;
        void started.ended.then((why) => {
          if (destroyed || my !== attempt) return;
          note = why;
          cast = null; running = false; info = null; p.close(); if (player === p) player = null; refresh();
        });
      }
      refresh();
    } catch (e) {
      if (!destroyed && my === attempt) {
        note = e instanceof Error ? e.message : String(e);
        p.close(); if (player === p) player = null;
        refresh();
      }
    } finally {
      if (my === attempt) { starting = false; pending = null; }
    }
  }

  async function stop(why = "stopped", message = "") {
    const my = ++attempt;
    pending?.abort();
    pending = null;
    const c = cast, hc = http;
    cast = null; http = null;
    const p = player;
    player = null;
    starting = false; running = false; info = null; note = message;
    p?.close();
    refresh();
    try { await (source.kind === "lan" ? hc?.stop(why) : c?.stop(why)); }
    catch (e) { if (!destroyed && my === attempt) note = e instanceof Error ? e.message : String(e); }
    refresh();
  }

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
    tick = setInterval(refresh, 250);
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
    } else if (autostart && ok) {
      void start();
    }
  });

  onDestroy(() => {
    destroyed = true;
    attempt++;
    clearInterval(tick);
    document.removeEventListener("fullscreenchange", onFullscreenChange);
    pending?.abort();
    if (source.kind === "lan") void http?.stop("page left");
    else if (source.kind === "usb") { void cast?.stop("page left"); source.client.close(); }
    cast = null; http = null;
    player?.close();
    player = null;
  });

  const phase = $derived.by(() => {
    if (source.kind === "demo") return "live";
    if (starting) return "connecting";
    if (running && snap) {
      if (snap.state === "live" || snap.state === "waiting" || snap.state === "stalled") return snap.state;
      return "connecting";
    }
    if (note) return "ended";
    return ok ? "idle" : "ended";
  });
  const tone = $derived(phase === "live" ? "ok" : phase === "connecting" ? "accent" : phase === "waiting" ? "warn" :
    phase === "stalled" ? "bad" : phase === "ended" && note ? "bad" : "idle");
  const label = $derived(phase === "live" ? "Live" : phase === "connecting" ? "Connecting" : phase === "waiting" ? "Waiting" :
    phase === "stalled" ? "Stalled" : phase === "ended" ? "Off" : "Ready");
  const detail = $derived(source.kind === "demo" ? "" : note || snap?.detail || "");
  const stats = $derived.by(() => {
    if (source.kind === "demo") return { fps: source.fps as number | null, ms: source.latencyMs as number | null, w: source.w as number | null, h: source.h as number | null };
    if (!running || !snap || snap.state !== "live") return null;
    const n = snap.now;
    const fps = n ? (n.shownFps > 0 ? n.shownFps : n.fps) : null;
    const ms = n?.shownMs ?? n?.linkMs ?? snap.rttMs;
    return { fps, ms, w: snap.info?.w ?? null, h: snap.info?.h ?? null };
  });
  const ratio = $derived.by(() => {
    const w = source.kind === "demo" ? source.w : info?.w;
    const ht = source.kind === "demo" ? source.h : info?.h;
    return w && ht ? `${w} / ${ht}` : "16 / 9";
  });
</script>

<div class="frame" class:full bind:this={frameEl} style:--ratio={ratio}>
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
    {#if source.kind !== "demo" && running}
      <button class="act" type="button" onclick={() => void stop()} title="Stop the stream" aria-label="Stop the stream">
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
    <canvas bind:this={canvas} class:shown={(source.kind === "demo" && demoReady) || running} aria-label="The goggles' screen">The goggles' screen</canvas>
    {#if source.kind !== "demo" && !running}
      <div class="overlay">
        {#if starting}
          <span class="spin" aria-hidden="true"><Icon name="refresh" size={24} /></span>
          <p class="small">Connecting…</p>
        {:else if !ok}
          <p class="small">{H264_UNSUPPORTED}</p>
        {:else}
          <span class="ico" aria-hidden="true"><Icon name="cast" size={28} /></span>
          {#if note}<p class="small fault" role="alert">{note}</p>{/if}
          <button class="primary" type="button" onclick={() => void start()}>
            {note ? "Try again" : source.kind === "usb" ? "Watch over USB" : "Watch over network"}
          </button>
        {/if}
      </div>
    {/if}
  </div>
</div>

<style>
  .frame {
    background: var(--surface); border: 1px solid var(--line); border-radius: var(--r); overflow: hidden;
    box-shadow: var(--shadow), inset 0 1px 0 rgb(255 255 255 / 0.05); display: flex; flex-direction: column; min-width: 0;
  }
  .bar { display: flex; flex: none; align-items: center; gap: 10px; padding: 7px 10px 7px 14px; border-bottom: 1px solid var(--line); min-height: 46px; flex-wrap: wrap; }
  .src { font: 650 11.5px/1 var(--f-ui); letter-spacing: 0.06em; text-transform: uppercase; color: var(--muted); }
  .stats { display: inline-flex; flex-wrap: wrap; align-items: center; gap: 4px 8px; color: var(--muted); font-size: 12.5px; margin-left: 2px; }
  .stats > span + span::before { content: "·"; margin-right: 8px; color: var(--line-strong); }
  .detail { font-size: 12.5px; color: var(--muted); min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 34ch; }
  .grow { flex: 1; }
  .act {
    min-height: 32px; padding: 0 10px; font-size: 13px; border-radius: 8px; gap: 6px;
    background: transparent; border-color: var(--line-strong); color: var(--muted);
  }
  .act:hover:not(:disabled) { color: var(--accent); border-color: var(--accent); }
  .act.icon { padding: 0 7px; }
  .act :global(svg), .act svg { width: 16px; height: 16px; }
  .act svg { fill: none; stroke: currentColor; stroke-width: 2; stroke-linecap: round; stroke-linejoin: round; }
  .viewport {
    position: relative; background: #000; width: 100%; aspect-ratio: var(--ratio, 16 / 9); max-height: 62vh;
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
  .frame:fullscreen { width: 100vw; height: 100vh; border: 0; border-radius: 0; background: #000; }
  .frame:fullscreen .viewport { flex: 1; width: 100%; aspect-ratio: auto; max-height: none; min-height: 0; }
  .frame:fullscreen .bar { background: #0b1416; border-bottom-color: #1f3034; }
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
</style>
