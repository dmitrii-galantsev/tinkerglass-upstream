<script lang="ts">
  import { onDestroy } from "svelte";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import ExternalPanel from "./ExternalPanel.svelte";
  import { NETWORK_CANDIDATES, normalizeGogglesBase } from "#web/network-discovery.ts";
  import { app } from "#web/app.svelte.ts";
  import { pressKeys, type KeyName } from "#core/input.ts";
  import { screenshot, type Shot } from "#core/screen.ts";

  let { snapshot = null, metadataError = "", networkKey }: {
    snapshot?: InstalledMods | null; metadataError?: string; networkKey?: (key: KeyName) => Promise<void>;
  } = $props();
  const mod = $derived(snapshot?.mods.find((item) => item.id === "screencast"));
  const hasPanel = $derived(mod?.release?.panel?.stored || mod?.local?.meta.panel);
  let showCast = $state(false);
  let host = $state("");
  const address = $derived(normalizeGogglesBase(host));
  let canvas: HTMLCanvasElement | undefined = $state();
  let frame: HTMLDivElement | undefined = $state();
  let live = $state(false);
  let shot = $state<{ w: number; h: number; ms: number } | null>(null);
  let note = $state<string | null>(null);
  let pressed = $state<KeyName | null>(null);
  let busy = $state(false);
  let alive = true;
  let timer: ReturnType<typeof setTimeout> | undefined;
  let queue: Promise<unknown> = Promise.resolve();

  function serial<T>(fn: () => Promise<T>) {
    const run = () => {
      if (!alive || (!networkKey && (!app.g || app.busy))) throw new Error("Remote unavailable");
      return fn();
    };
    return (queue = queue.then(run, run));
  }

  function draw(s: Shot) {
    if (!canvas) return;
    canvas.width = s.w;
    canvas.height = s.h;
    canvas.getContext("2d")?.putImageData(new ImageData(new Uint8ClampedArray(s.rgba.buffer as ArrayBuffer, s.rgba.byteOffset, s.rgba.byteLength), s.w, s.h), 0, 0);
  }

  async function refresh() {
    if (!alive || !app.g || busy) return;
    clearTimeout(timer);
    busy = true;
    const t0 = performance.now();
    try {
      const s = await serial(() => screenshot(app.g!.device(), { scale: 2 }));
      draw(s);
      shot = { w: s.w, h: s.h, ms: Math.round(performance.now() - t0) };
      note = null;
    } catch (e) {
      note = e instanceof Error ? e.message : String(e);
      live = false;
    } finally {
      busy = false;
      if (alive && live) timer = setTimeout(() => void refresh(), 700);
    }
  }

  async function press(k: KeyName) {
    if (!networkKey && !app.g) return;
    pressed = k;
    setTimeout(() => { if (pressed === k) pressed = null; }, 260);
    try {
      if (networkKey) {
        await serial(() => networkKey(k));
        note = null;
        return;
      }
      await serial(() => pressKeys(app.g!.device(), [k]));
      if (alive && !live) {
        clearTimeout(timer);
        timer = setTimeout(() => void refresh(), 350);
      }
    } catch (e) { note = e instanceof Error ? e.message : String(e); }
  }

  function toggleLive() {
    live = !live;
    clearTimeout(timer);
    if (live) void refresh();
  }

  async function save() {
    if (!app.g) return;
    try {
      const s = await serial(() => screenshot(app.g!.device(), { scale: 1 }));
      const c = document.createElement("canvas");
      c.width = s.w; c.height = s.h;
      c.getContext("2d")?.putImageData(new ImageData(new Uint8ClampedArray(s.rgba.buffer as ArrayBuffer, s.rgba.byteOffset, s.rgba.byteLength), s.w, s.h), 0, 0);
      const a = document.createElement("a");
      a.href = c.toDataURL("image/png");
      a.download = `goggles-${new Date().toISOString().replace(/[:.]/g, "-")}.png`;
      a.click();
    } catch (e) { note = e instanceof Error ? e.message : String(e); }
  }

  const KEYMAP: Record<string, KeyName> = {
    ArrowUp: "UP", ArrowDown: "DOWN", ArrowLeft: "LEFT", ArrowRight: "RIGHT",
    Enter: "OK", " ": "OK", Backspace: "BACK", Escape: "BACK",
  };
  function onKey(e: KeyboardEvent) {
    const k = KEYMAP[e.key];
    if (!k || e.ctrlKey || e.metaKey || e.altKey || !frame?.contains(document.activeElement) ||
        !document.activeElement?.matches(".screen, .controls button")) return;
    if (k === "OK" && !document.activeElement?.matches(".screen")) {
      if (e.repeat) e.preventDefault();
      return;
    }
    e.preventDefault();
    if (!e.repeat && (networkKey || !app.busy)) void press(k);
  }

  $effect(() => { if (app.g && canvas && !shot && !note) void refresh(); });
  onDestroy(() => { alive = false; clearTimeout(timer); });

  const age = $derived(shot ? `${shot.w}x${shot.h}, ${shot.ms} ms` : "");
</script>

<svelte:window onkeydown={onKey} />

<div class="remote" class:network={!!networkKey} class:split={showCast && hasPanel && app.status?.session.running} bind:this={frame}>
  {#if networkKey}
    {#if note}<p role="alert">{note}</p>{/if}
  {:else}
  <div class="frame">
    <div class="bar">
      <strong>Menu</strong>
      <button class="chip" class:on={live} onclick={toggleLive} aria-pressed={live} title="Refresh about once a second">
        <span class="dot"></span>Auto
      </button>
      <button class="chip" onclick={save} title="Save a full-size menu screenshot" aria-label="Save menu PNG">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 4v11m0 0-4-4m4 4 4-4M5 20h14" /></svg>
      </button>
      {#if age}<span class="meta">{age}</span>{/if}
    </div>
    <button class="screen" onclick={() => refresh()} aria-label="Goggles screen: click to refresh; then arrows, Enter = press, Backspace = back">
      <canvas bind:this={canvas} width="960" height="540" class:dim={!!note}></canvas>
    </button>

    {#if note}
      <div class="empty" role="alert">
        <p>{note}</p>
        <button onclick={() => refresh()} disabled={busy}>Try again</button>
      </div>
    {/if}
  </div>
  <div class="cast">
    {#if metadataError}
      <p role="alert">Screen Cast unavailable: {metadataError}</p>
    {:else if !snapshot}
      <p role="status">Checking for Screen Cast…</p>
    {:else if !mod || !hasPanel}
      <p>Install Screen Cast with its panel for live video.</p>
    {:else if !app.status?.session.running}
      <p>Start the mods to watch Screen Cast.</p>
    {:else}
      <button class="chip" aria-expanded={showCast} onclick={() => (showCast = !showCast)}>{showCast ? "Close Screen Cast" : "Show Screen Cast"}</button>
      {#if showCast}
        {#key mod}
          <ExternalPanel {snapshot} {mod} remote />
        {/key}
        <details>
          <summary>Watch over Wi-Fi</summary>
          <p>Network video and buttons open together in the goggle GUI.</p>
          <div class="row small">
            <a href={`${NETWORK_CANDIDATES[0]}/gui`} target="_blank" rel="noopener noreferrer">Hotspot</a>
            <a href={`${NETWORK_CANDIDATES[1]}/gui`} target="_blank" rel="noopener noreferrer">tinkerglass.local</a>
            <input type="text" bind:value={host} aria-label="Other goggles IP or name" placeholder="Other IP or name" />
            {#if address}<a href={`${address}/gui`} target="_blank" rel="noopener noreferrer">Open GUI</a>{/if}
          </div>
        </details>
      {/if}
    {/if}
  </div>
  {/if}
  <div class="deck">
    {#if networkKey}
      <p>Focus OK to use the arrow keys, Enter and Backspace. Open the goggle GUI for live video.</p>
    {:else}
      <p>Tap the menu to refresh. With the menu focused, use arrows, Enter for OK and Backspace to go back.</p>
    {/if}
    <div class="controls">
      <button class="back" class:hit={pressed === "BACK"} onclick={() => press("BACK")} aria-label="Back" title="Back (Backspace)">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 14 4 9l5-5" /><path d="M4 9h10.5a5.5 5.5 0 0 1 0 11H11" /></svg>
      </button>
      <div class="pad" role="group" aria-label="Joystick">
        <button class="dir up" class:hit={pressed === "UP"} onclick={() => press("UP")} aria-label="Up"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 15 6-6 6 6" /></svg></button>
        <button class="dir right" class:hit={pressed === "RIGHT"} onclick={() => press("RIGHT")} aria-label="Right"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="m9 6 6 6-6 6" /></svg></button>
        <button class="dir down" class:hit={pressed === "DOWN"} onclick={() => press("DOWN")} aria-label="Down"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 9 6 6 6-6" /></svg></button>
        <button class="dir left" class:hit={pressed === "LEFT"} onclick={() => press("LEFT")} aria-label="Left"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="m15 6-6 6 6 6" /></svg></button>
        <button class="ok" class:hit={pressed === "OK"} onclick={() => press("OK")} title="Press (Enter)">OK</button>
      </div>
    </div>
  </div>
</div>

<style>
  .remote {
    --glass: rgba(10, 16, 18, 0.55);
    --glass-line: rgba(255, 255, 255, 0.16);
    --glyph: #e8f1f1;
    display: grid; grid-template-columns: minmax(0, 1fr); gap: 12px; align-items: start;
    padding: 12px; background: var(--sunk); color: var(--glyph); border-radius: var(--r);
  }
  .remote p { font-size: 14px; color: #b5c8c9; overflow-wrap: anywhere; }
  .cast { display: grid; justify-items: start; gap: 10px; min-width: 0; }
  .cast details { max-width: 100%; padding: 10px; background: var(--surface); color: var(--ink); border-radius: var(--r); }
  .cast details p { color: var(--muted); margin-block: 8px; }
  .cast input { min-width: 0; width: 100%; }
  .cast :global(.stack) { width: 100%; min-width: 0; background: var(--surface); color: var(--ink); padding: 8px; border-radius: var(--r); }
  .deck { display: flex; gap: 16px; align-items: center; justify-content: space-between; grid-column: 1 / -1; }
  .deck p { max-width: 47ch; }
  .frame { background: #05090a; border-radius: var(--r); overflow: hidden; }
  .frame:focus-within { box-shadow: 0 0 0 2px var(--accent), 0 10px 30px rgba(0, 0, 0, 0.25); }
  .screen { all: unset; display: block; width: 100%; aspect-ratio: 16 / 9; cursor: pointer; }
  canvas { display: block; width: 100%; height: 100%; object-fit: contain; transition: opacity 0.2s; }
  canvas.dim { opacity: 0.25; }

  .empty { display: grid; justify-items: start; gap: 8px; padding: 12px; }

  .bar { padding: 8px; display: flex; gap: 8px; align-items: center; }
  .chip {
    display: inline-flex; align-items: center; gap: 7px; padding: 6px 11px; min-height: 30px;
    font: 600 12px/1 var(--f-ui); color: var(--glyph); background: var(--glass); border: 1px solid var(--glass-line);
    border-radius: var(--r); backdrop-filter: blur(10px); -webkit-backdrop-filter: blur(10px);
  }
  .chip:hover:not(:disabled) { border-color: var(--accent); }
  .chip svg { width: 15px; height: 15px; }
  .chip.on { color: #fff; }
  .dot { width: 7px; height: 7px; border-radius: 50%; background: #7d8b8d; }
  .on .dot { background: var(--acc); }
  .meta { margin-left: auto; font: 500 11px/1 var(--f-mono); color: rgba(232, 241, 241, 0.7); text-shadow: 0 1px 2px #000; }

  svg { fill: none; stroke: currentColor; stroke-width: 2.2; stroke-linecap: round; stroke-linejoin: round; }

  .controls {
    --pad: 144px;
    display: flex; flex: none; align-items: center; gap: 20px;
  }
  .controls button { padding: 0; border: 0; color: var(--glyph); background: none; cursor: pointer; min-height: 0; }
  .controls button:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }

  .back {
    width: calc(var(--pad) * 0.42); height: calc(var(--pad) * 0.42); border-radius: 50% !important;
    display: grid; place-items: center; margin-bottom: 4px;
    background: var(--glass) !important; border: 1px solid var(--glass-line) !important;
    backdrop-filter: blur(10px); -webkit-backdrop-filter: blur(10px);
    transition: transform 0.08s, box-shadow 0.15s;
  }
  .back svg { width: 46%; height: 46%; }

  .pad {
    position: relative; width: var(--pad); height: var(--pad); border-radius: 50%;
    background: radial-gradient(circle at 50% 38%, rgba(255, 255, 255, 0.10), transparent 62%), var(--glass);
    border: 1px solid var(--glass-line); backdrop-filter: blur(10px); -webkit-backdrop-filter: blur(10px);
    box-shadow: 0 6px 18px rgba(0, 0, 0, 0.35);
  }
  .dir {
    position: absolute; width: 34%; height: 34%; display: grid; place-items: center; border-radius: var(--r);
    transition: transform 0.08s, color 0.15s;
  }
  .dir svg { width: 62%; height: 62%; }
  .dir:hover { color: #fff; }
  .up { top: 2%; left: 33%; }
  .down { bottom: 2%; left: 33%; }
  .left { left: 2%; top: 33%; }
  .right { right: 2%; top: 33%; }
  .ok {
    position: absolute; inset: 31%; border-radius: 50% !important;
    background: linear-gradient(160deg, rgba(255, 255, 255, 0.28), rgba(255, 255, 255, 0.06)) !important;
    border: 1px solid rgba(255, 255, 255, 0.22) !important;
    box-shadow: inset 0 1px 0 rgba(255, 255, 255, 0.25), 0 2px 6px rgba(0, 0, 0, 0.4);
    transition: transform 0.08s, box-shadow 0.15s;
  }
  .hit { color: var(--accent) !important; }
  .ok.hit, .back.hit { transform: scale(0.92); box-shadow: 0 0 0 3px color-mix(in srgb, var(--accent) 55%, transparent) !important; }
  .dir.hit { transform: scale(0.88); }

  @media (min-width: 760px) {
    .split { grid-template-columns: repeat(2, minmax(0, 1fr)); }
    .remote:not(.split, .network) { grid-template-columns: minmax(0, 1fr) 230px; }
    .remote:not(.split, .network) .frame { grid-row: span 2; }
    .remote:not(.split, .network) .deck { grid-column: 2; flex-direction: column; }
  }
  @media (pointer: coarse), (max-width: 560px) {
    .chip { min-height: 44px; }
  }
  @media (max-width: 560px) {
    .deck { flex-direction: column-reverse; }
    .meta { display: none; }
  }
</style>
