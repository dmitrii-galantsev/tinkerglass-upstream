<script module lang="ts">
  import { LISTENER_FIELDS } from "./settings.ts";
  /** The settings this panel shows itself (Listeners.svelte); the mod card's form leaves them out. */
  export const handles: string[] = [...LISTENER_FIELDS];
</script>

<script lang="ts">
  // Screen Cast panel: the goggles' liveview or the drone's camera on this page, over the USB video
  // interface. The bridge is started through the control link; no ADB involved. The H.264 player is
  // CastView.svelte (shared with the "Watch the cast" card); the raw NV12 path is only here.
  import { onDestroy, onMount } from "svelte";
  import Listeners from "./Listeners.svelte";
  import { app } from "#web/app.svelte.ts";
  import Message from "#web/components/Message.svelte";
  import { Role } from "#core/link.ts";
  import { startCast, type Cast } from "./cast.ts";
  import CastHealth from "./CastHealth.svelte";
  import CastView from "./CastView.svelte";
  import { Health, type Snapshot } from "./health.ts";
  import { nv12Size, nv12ToRgba } from "./nv12.ts";
  import { PIXFMT, type Format, type Info } from "./wire.ts";

  const FORMAT_KEY = "tinkerglass.screencast.format";
  const FORMATS: Format[] = ["h264", "nv12"];
  // storage a browser policy blocks throws on access: the panel then starts with the default format
  const saved = (() => { try { return localStorage.getItem(FORMAT_KEY) as Format | null; } catch { return null; } })();

  let scale = $state<1 | 2 | 4>(2);
  let fps = $state(30);
  let format = $state<Format>(saved && FORMATS.includes(saved) ? saved : "h264");
  let cast = $state<Cast | null>(null);
  let info = $state<Info | null>(null);
  let starting = $state(false);
  let note = $state("");
  let canvas: HTMLCanvasElement | undefined = $state();
  const health = new Health(true);
  let snap = $state<Snapshot | null>(null);
  let tick: ReturnType<typeof setInterval> | undefined;

  let destroyed = false;
  let pending: AbortController | null = null;
  let decoding = false;

  function refresh() {
    snap = health.snapshot();
  }
  onMount(() => { tick = setInterval(() => { if (snap) refresh(); }, 250); });

  async function draw(data: Uint8Array, i: Info, ptsUs: number) {
    const ctx = canvas?.getContext("2d");
    if (!canvas || !ctx) return;
    if (decoding) { health.skipped(); return; }          // a frame that comes while one decodes is dropped
    decoding = true;
    try {
      if (canvas.width !== i.w || canvas.height !== i.h) { canvas.width = i.w; canvas.height = i.h; }
      if (data.length !== nv12Size(i.w, i.h)) return;
      const img = new ImageData(i.w, i.h);
      nv12ToRgba(data, i.w, i.h, img.data);
      ctx.putImageData(img, 0, 0);
      health.shown(ptsUs);
    } catch (e) {
      note = `cannot show a frame: ${(e as Error).message}`;
    } finally {
      decoding = false;
    }
  }

  async function start() {
    const usb = app.usb ?? app.dev?.usb;
    if (!usb) return;
    note = "";
    starting = true;
    health.reset();
    refresh();
    pending = new AbortController();
    try {
      const started = await startCast({
        usb, control: app.link, role: Role.WEB_APP, client: "tinkerglass web app", health,
        want: { format, scale, fps },
        onFrame: (data, i, ptsUs) => { if (i.pixfmt === PIXFMT.NV12) void draw(data, i, ptsUs); },
        onLog: (l) => app.log(`screencast: ${l}`),
        signal: pending.signal,
      });
      if (destroyed) { await started.stop("page left"); return; }      // the panel went away while starting
      cast = started;
      info = cast.info;
      cast.ended.then((why) => { note = `ended: ${why}`; cast = null; info = null; refresh(); });
    } catch (e) {
      note = e instanceof Error ? e.message : String(e);
      refresh();
    } finally {
      starting = false;
      pending = null;
    }
  }
  const stop = () => cast?.stop("stopped");
  const pick = (f: Format) => { format = f; try { localStorage.setItem(FORMAT_KEY, f); } catch { /* not kept */ } };
  onDestroy(() => { destroyed = true; clearInterval(tick); pending?.abort(); void cast?.stop("page left"); });
</script>

{#if app.usbStock}
<div class="stack tight">
  <div class="note warn small">
    <strong>The goggles are in DJI's USB mode.</strong>
    <span>Screen Cast needs the tinkerglass USB mode (a power-on start enters it by itself).</span>
  </div>
  <div><button class="primary" onclick={app.switchUsb} disabled={!!app.busy}>{app.busy === "Switching USB" ? "Switching…" : "Switch USB for PC apps"}</button></div>
</div>
{:else}
<div class="stack tight">
  <p class="small muted">
    {#if format === "h264"}The goggles' own H.264 liveview: the drone's video with the OSD, as the phone app gets it.{:else}The drone's own camera picture, without OSD or menus, as raw frames (USB 2.0 carries 720×540 at about 28 fps or the full 1440×1080 at about 10).{/if}
    Uses the USB video interface, so PC Display can't run meanwhile.
  </p>
  <div class="row small">
    {#if format !== "h264"}
    <label>Size
      <select bind:value={scale} disabled={starting}>
        <option value={1}>1440×1080 (full)</option>
        <option value={2}>720×540</option>
        <option value={4}>360×270</option>
      </select>
    </label>
    <label>fps
      <select bind:value={fps} disabled={starting}>
        {#each [5, 10, 15, 20, 30] as f (f)}<option value={f}>{f}</option>{/each}
      </select>
    </label>
    {/if}
    <label>Format
      <select value={format} onchange={(e) => pick(e.currentTarget.value as Format)} disabled={starting || !!cast}>
        <option value="h264">H.264 liveview (drone video + OSD)</option>
        <option value="nv12">Drone camera (no OSD, raw)</option>
      </select>
    </label>
  </div>
  {#if format === "h264"}
    <CastView usb={app.usb ?? app.dev?.usb} control={app.link} health />
  {:else}
    {#if !cast}
      <div><button class="primary" onclick={start} disabled={starting || !(app.usb ?? app.dev?.usb)}>{starting ? "Starting…" : "Start"}</button></div>
    {:else}
      <div class="row">
        <button onclick={stop}>Stop</button>
        {#if info}<span class="small mono">{info.fps} fps asked</span>{/if}
      </div>
    {/if}
    {#if snap}<CastHealth {snap} />{/if}
    <canvas bind:this={canvas} class:hidden={!cast} aria-label="The goggles' video"></canvas>
  {/if}
  {#if format === "h264"}
    <p class="small muted">
      The encoder is DJI's (H.264 High, 20 Mbit/s cap, a key frame every 30 frames) and runs for the phone app whether or not anyone
      watches. Nothing outside the media service can change its bitrate, key-frame interval or size, so this panel has no controls for them.
    </p>
  {/if}
  {#if note}<div class="small muted"><Message text={note} /></div>{/if}
</div>
{/if}
<Listeners />

<style>
  .tight { gap: 8px; }
  label { display: inline-flex; gap: 6px; align-items: center; }
  .hidden { display: none; }
  canvas { max-width: 100%; height: auto; border: 1px solid var(--line, #333); border-radius: 6px; background: #000; }
</style>
