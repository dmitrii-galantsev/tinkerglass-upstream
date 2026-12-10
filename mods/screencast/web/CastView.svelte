<script lang="ts">
  // The cast player, one component for the panel and for the "Watch the cast" card: over USB the
  // bridge is started (or joined) through the control link as the panel always did, over the
  // network the same stream comes from fetch() and is decoded with WebCodecs. H.264 only: the
  // drone's raw NV12 stays in the panel.
  import { onDestroy, onMount } from "svelte";
  import type { ControlLink } from "#core/link.ts";
  import { Role } from "#core/link.ts";
  import Message from "#web/components/Message.svelte";
  import CastHealth from "./CastHealth.svelte";
  import { startCast, type Cast } from "./cast.ts";
  import { Health, type Snapshot } from "./health.ts";
  import { accessUnit, type AccessUnit } from "./h264.ts";
  import { openHttpCast } from "./httpcast.ts";
  import { canDecodeH264, H264_UNSUPPORTED, H264Player } from "./player.ts";
  import { PIXFMT, type Info } from "./wire.ts";

  interface Props {
    /** over USB: the goggles; the bridge is started or joined through the control link */
    usb?: USBDevice;
    /** the control link the app already holds (a running bridge is joined through it) */
    control?: ControlLink | null;
    /** over the network: the bridge's HTTP base, "http://192.168.4.1:47802" */
    lan?: string;
    /** start by itself on mount (the card's Watch button already asked for it) */
    autostart?: boolean;
    /** the health table under the picture (the panel shows it, the card does not) */
    health?: boolean;
  }
  let { usb, control, lan, autostart = false, health = false }: Props = $props();

  const ok = canDecodeH264();
  let canvas: HTMLCanvasElement | undefined = $state();
  let cast: Cast | null = $state(null);
  let http = $state<{ ended: Promise<string>; stop: (why?: string) => Promise<void> } | null>(null);
  let info = $state<Info | null>(null);
  let starting = $state(false);
  let running = $state(false);
  let note = $state("");
  let player: H264Player | null = null;
  const h = new Health(true);
  let snap = $state<Snapshot | null>(null);
  let tick: ReturnType<typeof setInterval> | undefined;
  let destroyed = false;
  let pending: AbortController | null = null;

  /** fetch with the private address space named: Local Network Access from the https page. */
  const localFetch = ((url: string, init?: RequestInit) =>
    fetch(url, { ...init, targetAddressSpace: "local" } as RequestInit)) as typeof fetch;

  function refresh() {
    if (player) h.decodeQueue(player.queue);
    snap = h.snapshot();
  }

  function frame(data: Uint8Array, ptsUs: number, au: AccessUnit | null) {
    void player?.push(data, ptsUs, au ?? accessUnit(data));
  }

  async function start() {
    if (starting || running) return;
    note = "";
    if (!ok) { note = H264_UNSUPPORTED; return; }
    starting = true;
    h.reset();
    refresh();
    pending = new AbortController();
    player = new H264Player(canvas!, (why) => { note = why; }, {
      shown: (ptsUs) => h.shown(ptsUs),
      skipped: () => h.skipped(),
    });
    try {
      if (lan) {
        const started = await openHttpCast({
          base: lan, fetch: localFetch, signal: pending.signal,
          onFrame: (data, ptsUs) => { h.rx(data.length); h.frame(data.length, accessUnit(data).key, ptsUs); frame(data, ptsUs, null); },
          onStat: (stat) => h.stat(stat),
        });
        if (destroyed) { await started.stop("page left"); return; }
        http = started;
        h.start(started.info);
        info = started.info;
        running = true;
        void started.ended.then((why) => { note = `ended: ${why}`; running = false; info = null; player?.close(); player = null; refresh(); });
      } else if (usb) {
        const started = await startCast({
          usb, control, role: Role.WEB_APP, client: "tinkerglass web app", health: h,
          want: { format: "h264" },
          onFrame: (data, _i, ptsUs, au) => frame(data, ptsUs, au),
          onLog: (l) => console.info(`screencast: ${l}`),
          signal: pending.signal,
        });
        if (destroyed) { await started.stop("page left"); return; }
        cast = started;
        h.start(started.info);
        info = started.info;
        running = true;
        void started.ended.then((why) => { note = `ended: ${why}`; cast = null; running = false; info = null; player?.close(); player = null; refresh(); });
      }
      refresh();
    } catch (e) {
      note = e instanceof Error ? e.message : String(e);
      player?.close();
      player = null;
      refresh();
    } finally {
      starting = false;
      pending = null;
    }
  }

  const stop = async (why = "stopped") => {
    await (lan ? http?.stop(why) : cast?.stop(why));
    running = false;
  };

  onMount(() => {
    tick = setInterval(() => { if (snap) refresh(); }, 250);
    if (autostart) void start();
  });
  onDestroy(() => {
    destroyed = true;
    clearInterval(tick);
    pending?.abort();
    void (lan ? http?.stop("page left") : cast?.stop("page left"));
    player?.close();
  });

  const phase = $derived(starting ? "connecting" : running ? (snap?.state === "stalled" ? "stalled" : "live") : note ? "ended" : ok ? "idle" : "ended");
  const label = $derived(phase === "connecting" ? "Connecting" : phase === "live" ? "Live" : phase === "stalled" ? "Waiting for frames" : phase === "ended" ? "Not playing" : "Ready");
</script>

<div class="cast stack tight">
  <div class="row between">
    <span class="row tight">
      <span class="pill {phase}">{label}</span>
      {#if info}<span class="small mono muted">{info.w}×{info.h}</span>{/if}
    </span>
    {#if running}
      <button onclick={() => stop()}>Stop</button>
    {:else}
      <button class="primary" onclick={start} disabled={starting || !ok}>{starting ? "Starting…" : "Watch"}</button>
    {/if}
  </div>
  <canvas bind:this={canvas} class:hidden={!running} aria-label="The goggles' video"></canvas>
  {#if health && snap}<CastHealth {snap} />{/if}
  {#if note}<div class="small muted"><Message text={note} /></div>{/if}
</div>

<style>
  .tight { gap: 8px; }
  .hidden { display: none; }
  .pill { font-size: 12.5px; font-weight: 620; padding: 2px 9px; border-radius: 999px; background: var(--surface-2); color: var(--muted); }
  .pill.live { background: var(--ok-soft, #1c3a2b); color: var(--ok); }
  .pill.connecting, .pill.idle { background: var(--accent-soft); color: var(--accent); }
  .pill.stalled { background: var(--warn-soft, #3a3520); color: var(--warn); }
  .pill.ended { background: var(--bad-soft); color: var(--bad); }
  canvas { max-width: 100%; height: auto; border: 1px solid var(--line); border-radius: var(--r-sm, 8px); background: #000; }
</style>
