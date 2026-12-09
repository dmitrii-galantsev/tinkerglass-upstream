<script lang="ts">
  // The progress of an install, try, update or restart: a ring with the overall progress and
  // the time left, the steps with the current one animated, and a line about what happens now.
  // The estimate is lib/progress.ts: measured where it can be, "estimating" where it can't.
  import { onDestroy } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { STEPS, estimate, formatRemaining } from "#web/progress.ts";
  import Icon from "./Icon.svelte";

  /** compact: in the overview (restart, applying settings); slim: one line while the final
   *  health check of an install runs behind the overview */
  let { compact = false, slim = false }: { compact?: boolean; slim?: boolean } = $props();
  let now = $state(Date.now());
  const tick = setInterval(() => (now = Date.now()), 250);
  onDestroy(() => clearInterval(tick));

  const tl = $derived(app.progress);
  const est = $derived(tl ? estimate(tl, now) : null);
  // the ring never runs backwards when an estimate grows
  let shown = 0;
  const fraction = $derived.by(() => {
    const f = Math.max(shown, est?.fraction ?? 0);
    shown = f;
    return f;
  });
  const steps = $derived(tl ? STEPS.filter((s) => tl.steps.includes(s.key)) : []);
  const left = $derived(formatRemaining(est?.remainingS ?? null));
  const R = 52,
    C = 2 * Math.PI * R;
  let showLog = $state(false);
  const verb = $derived(
    ({ try: "Trying", update: "Updating", install: "Installing", restart: "Restarting", save: "Applying" } as const)[
      app.op?.kind ?? "install"
    ],
  );
</script>

{#if tl && est && slim}
  <div class="slim" role="status">
    <span class="spin"></span>
    <span class="txt">
      <strong>Making sure the mods stay up</strong>
      <span class="muted">· {left ? `about ${left} left` : "estimating…"}</span>
    </span>
    <span class="muted small why">
      {app.op?.kind === "update"
        ? "If they crash in this time, the previous version comes back by itself."
        : "If they crash in this time, the goggles go back to their normal menu."}
    </span>
    <span class="bar-s"><span style="width: {Math.round(fraction * 100)}%"></span></span>
  </div>
{:else if tl && est}
  <div class="working card" class:compact aria-busy="true">
    <div
      class="ring"
      role="progressbar"
      aria-valuemin={0}
      aria-valuemax={100}
      aria-valuenow={Math.round(fraction * 100)}
      aria-label="Progress"
    >
      <svg viewBox="0 0 120 120" width="100%" height="100%" aria-hidden="true">
        <circle cx="60" cy="60" r={R} class="track" />
        <circle cx="60" cy="60" r={R} class="bar" stroke-dasharray={C} stroke-dashoffset={C * (1 - fraction)} />
        <circle cx="60" cy="60" r={R} class="sheen" stroke-dasharray="10 {C}" />
      </svg>
      <div class="center">
        <span class="pct">{Math.round(fraction * 100)}<small>%</small></span>
        <span class="left">{left ? `about ${left} left` : "estimating…"}</span>
      </div>
    </div>

    <div class="side">
      <div class="stack tight">
        <span class="eyebrow">{verb}</span>
        <h2>{app.op?.title ?? app.busy ?? "Working"}…</h2>
        {#if !compact}<p class="muted small">
            Keep the goggles plugged in. Their screen goes dark for a moment while the menu restarts.
          </p>{/if}
      </div>
      <ol class="steps">
        {#each steps as s (s.key)}
          {@const st = est.states[s.key]}
          <li class={st}>
            <span class="mark">
              {#if st === "done"}<Icon name="check" size={14} />{:else if st === "now"}<span class="spin"></span>{/if}
            </span>
            <span class="label">
              {s.label}
              {#if st === "now" && est.detail}<span class="detail">{est.detail}</span>{/if}
              {#if st === "now" && s.key === "upload" && tl.upload.total}
                <span class="mini">
                  <span style="width: {Math.round((tl.upload.done / tl.upload.total) * 100)}%"></span>
                </span>
              {/if}
            </span>
          </li>
        {/each}
      </ol>
      {#if !compact}
        <div>
          <button class="link small" onclick={() => (showLog = !showLog)} aria-expanded={showLog}>
            {showLog ? "Hide" : "Show"} details
          </button>
        </div>
        {#if showLog}<pre class="log">{app.lines.slice(-30).join("\n")}</pre>{/if}
      {/if}
    </div>
  </div>
{/if}

<style>
  .working {
    grid-template-columns: 220px 1fr;
    gap: 40px;
    align-items: center;
    padding: 34px;
    max-width: 860px;
    margin-inline: auto;
    width: 100%;
  }
  .ring {
    position: relative;
    width: 220px;
    aspect-ratio: 1;
  }
  .ring svg {
    transform: rotate(-90deg);
    display: block;
    overflow: visible;
  }
  .track {
    fill: none;
    stroke: var(--surface-2);
    stroke-width: 9;
  }
  .bar {
    fill: none;
    stroke: var(--accent);
    stroke-width: 9;
    stroke-linecap: round;
    transition: stroke-dashoffset 0.6s cubic-bezier(0.3, 0.7, 0.4, 1);
    filter: drop-shadow(0 0 6px color-mix(in srgb, var(--accent) 45%, transparent));
  }
  /* a light that circles the track: the work goes on even when a step takes a while */
  .sheen {
    fill: none;
    stroke: var(--accent);
    stroke-opacity: 0.35;
    stroke-width: 9;
    stroke-linecap: round;
    transform-origin: 60px 60px;
    animation: orbit 2.6s linear infinite;
  }
  @keyframes orbit {
    to {
      transform: rotate(360deg);
    }
  }
  .center {
    position: absolute;
    inset: 0;
    display: grid;
    place-content: center;
    text-align: center;
    gap: 4px;
  }
  .pct {
    font-size: 48px;
    font-weight: 760;
    letter-spacing: -0.03em;
    line-height: 1;
    font-variant-numeric: tabular-nums;
  }
  .pct small {
    font-size: 20px;
    color: var(--muted);
    font-weight: 650;
    margin-left: 2px;
  }
  .left {
    font-size: 13px;
    color: var(--muted);
    font-variant-numeric: tabular-nums;
  }
  .side {
    display: grid;
    gap: 18px;
    min-width: 0;
  }
  .tight {
    gap: 6px;
  }
  .steps {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
    gap: 2px;
  }
  .steps li {
    display: flex;
    gap: 12px;
    align-items: flex-start;
    padding: 6px 0;
    color: var(--muted);
    position: relative;
  }
  /* the line between the marks */
  .steps li:not(:last-child)::before {
    content: "";
    position: absolute;
    left: 11px;
    top: 32px;
    bottom: -4px;
    width: 2px;
    background: var(--line);
  }
  .steps li.done:not(:last-child)::before {
    background: var(--ok);
  }
  .mark {
    width: 24px;
    height: 24px;
    border-radius: 50%;
    border: 2px solid var(--line-strong);
    display: inline-grid;
    place-items: center;
    flex: none;
    background: var(--surface);
    position: relative;
    z-index: 1;
  }
  .done {
    color: var(--ink);
  }
  .done .mark {
    background: var(--ok);
    border-color: var(--ok);
    color: var(--surface);
  }
  .now {
    color: var(--ink);
    font-weight: 650;
  }
  .now .mark {
    border-color: var(--accent);
    box-shadow: 0 0 0 4px var(--accent-soft);
  }
  .spin {
    width: 12px;
    height: 12px;
    border-radius: 50%;
    border: 2px solid var(--accent);
    border-right-color: transparent;
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .label {
    display: grid;
    gap: 4px;
    padding-top: 1px;
    min-width: 0;
  }
  .detail {
    font-weight: 450;
    font-size: 13.5px;
    color: var(--muted);
  }
  .mini {
    display: block;
    height: 5px;
    border-radius: 99px;
    background: var(--surface-2);
    overflow: hidden;
    max-width: 320px;
  }
  .mini span {
    display: block;
    height: 100%;
    background: var(--accent) var(--grad);
    border-radius: inherit;
    transition: width 0.3s;
  }
  .compact {
    grid-template-columns: 112px 1fr;
    gap: 24px;
    padding: 22px;
    max-width: none;
  }
  .compact .ring {
    width: 112px;
  }
  .compact .pct {
    font-size: 26px;
  }
  .compact .pct small {
    font-size: 13px;
  }
  .compact .left {
    font-size: 11px;
  }
  .compact .steps li {
    padding: 3px 0;
  }
  .slim {
    display: grid;
    grid-template-columns: auto 1fr;
    gap: 6px 10px;
    align-items: center;
    font-size: 14px;
    padding: 12px 14px;
    border-radius: var(--r-sm);
    background: var(--surface-2);
  }
  .slim .why {
    grid-column: 1 / -1;
  }
  .slim .bar-s {
    grid-column: 1 / -1;
    height: 4px;
    border-radius: 99px;
    background: var(--line);
    overflow: hidden;
  }
  .slim .bar-s span {
    display: block;
    height: 100%;
    background: var(--accent) var(--grad);
    transition: width 0.6s;
  }
  @media (max-width: 700px) {
    .working {
      grid-template-columns: 1fr;
      justify-items: center;
      gap: 22px;
      padding: 22px 18px;
    }
    .side {
      width: 100%;
    }
    .ring {
      width: 180px;
    }
    .compact {
      grid-template-columns: 92px 1fr;
      justify-items: stretch;
      align-items: start;
    }
    .compact .ring {
      width: 92px;
    }
    .compact .pct {
      font-size: 21px;
    }
    .compact .left {
      display: none;
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .sheen {
      display: none;
    }
    .spin {
      border-right-color: var(--accent);
    }
  }
</style>
