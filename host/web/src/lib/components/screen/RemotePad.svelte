<script lang="ts">
  import { onDestroy } from "svelte";
  import type { KeyName } from "#core/input.ts";

  let { onpress, disabled = false }: { onpress: (key: KeyName) => Promise<void> | void; disabled?: boolean } = $props();

  let pressed = $state<KeyName | null>(null);
  let error = $state("");
  let clear: ReturnType<typeof setTimeout> | undefined;

  async function press(key: KeyName) {
    if (disabled) return;
    error = "";
    pressed = key;
    clearTimeout(clear);
    try {
      await onpress(key);
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      clear = setTimeout(() => { if (pressed === key) pressed = null; }, 70);
    }
  }

  const KEYMAP: Record<string, KeyName> = {
    ArrowUp: "UP", ArrowDown: "DOWN", ArrowLeft: "LEFT", ArrowRight: "RIGHT",
    Enter: "OK", " ": "OK", Backspace: "BACK", Escape: "BACK",
  };
  function onKeydown(e: KeyboardEvent) {
    if (disabled || e.ctrlKey || e.metaKey || e.altKey) return;
    const key = KEYMAP[e.key];
    if (!key) return;
    const target = e.target instanceof Element ? e.target : null;
    if (target?.closest("input, select, textarea, [contenteditable='true']")) return;
    if ((key === "OK" || e.key === "Enter" || e.key === " ") && target?.closest("button, a, summary, [role='button']")) return;
    e.preventDefault();
    if (!e.repeat) void press(key);
  }

  onDestroy(() => clearTimeout(clear));
</script>

<div class="padwrap" class:disabled role="toolbar" aria-label="Goggles remote buttons" aria-describedby="pad-hint"
  tabindex={disabled ? -1 : 0} onkeydown={onKeydown}>
  <div class="controls">
    <button class="back" class:hit={pressed === "BACK"} type="button" onclick={() => void press("BACK")}
      disabled={disabled} aria-label="Back" title="Back (Backspace)">
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 14 4 9l5-5" /><path d="M4 9h10.5a5.5 5.5 0 0 1 0 11H11" /></svg>
      <span>Back</span>
    </button>
    <div class="pad">
      <button class="dir up" class:hit={pressed === "UP"} type="button" onclick={() => void press("UP")}
        disabled={disabled} aria-label="Up" title="Up">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 15 6-6 6 6" /></svg>
      </button>
      <button class="dir right" class:hit={pressed === "RIGHT"} type="button" onclick={() => void press("RIGHT")}
        disabled={disabled} aria-label="Right" title="Right">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m9 6 6 6-6 6" /></svg>
      </button>
      <button class="dir down" class:hit={pressed === "DOWN"} type="button" onclick={() => void press("DOWN")}
        disabled={disabled} aria-label="Down" title="Down">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 9 6 6 6-6" /></svg>
      </button>
      <button class="dir left" class:hit={pressed === "LEFT"} type="button" onclick={() => void press("LEFT")}
        disabled={disabled} aria-label="Left" title="Left">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m15 6-6 6 6 6" /></svg>
      </button>
      <button class="ok" class:hit={pressed === "OK"} type="button" onclick={() => void press("OK")}
        disabled={disabled} aria-label="OK" title="OK (Enter)">OK</button>
    </div>
  </div>
  <p id="pad-hint" class="hint small muted">Keyboard works while this pad has focus.</p>
  {#if error}<p class="small err" role="alert">{error}</p>{/if}
</div>

<style>
  .padwrap { display: grid; gap: 6px; justify-items: center; border-radius: var(--r-sm); container: pad / inline-size; }
  .padwrap:focus-visible { outline: 2px solid var(--accent); outline-offset: 4px; }
  /* --ph is the picture's height where the page sets it: the pad never outgrows its picture */
  .controls { --pad: min(clamp(128px, calc(var(--ph, 999px) - 90px), 176px), calc(100cqw - 98px)); display: flex; align-items: center; justify-content: center; gap: 14px; }
  .controls button { padding: 0; color: var(--ink); cursor: pointer; min-height: 44px; }
  .controls button:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
  .controls svg { fill: none; stroke: currentColor; stroke-width: 2.2; stroke-linecap: round; stroke-linejoin: round; }
  .controls .back {
    width: 84px; height: 48px; border-radius: 10px; display: inline-flex; gap: 6px;
    background: var(--surface-2); border: 1px solid var(--line-strong); font: 650 16px/1 var(--f-ui);
    box-shadow: 0 2px 6px rgb(6 50 52 / 0.12), inset 0 1px 0 rgb(255 255 255 / 0.35);
    transition: transform 0.08s, color 0.15s, background-color 0.15s;
  }
  .back svg { width: 20px; height: 20px; }
  .pad {
    position: relative; width: var(--pad); height: var(--pad); border-radius: 50%; flex: none;
    background: radial-gradient(circle at 50% 38%, color-mix(in srgb, var(--ink) 8%, transparent), transparent 62%), var(--surface-2);
    border: 1px solid var(--line-strong);
    box-shadow: 0 6px 16px rgb(6 50 52 / 0.14), inset 0 1px 0 rgb(255 255 255 / 0.28);
  }
  .dir {
    position: absolute; width: 36%; height: 36%; min-height: 0 !important; display: grid; place-items: center; border-radius: 10px;
    background: var(--surface); border: 1px solid var(--line) !important;
    box-shadow: 0 1px 3px rgb(6 50 52 / 0.12);
    transition: transform 0.08s, color 0.15s, background-color 0.15s;
  }
  .dir svg { width: 62%; height: 62%; }
  .dir:hover:not(:disabled) { color: var(--accent); border-color: var(--accent) !important; }
  .up { top: 2%; left: 32%; }
  .down { bottom: 2%; left: 32%; }
  .left { left: 2%; top: 32%; }
  .right { right: 2%; top: 32%; }
  .ok {
    position: absolute; inset: 32%; min-height: 0 !important; border-radius: 50%; display: grid; place-items: center;
    font: 720 16px/1 var(--f-ui); letter-spacing: 0.02em; color: var(--ink);
    background: color-mix(in srgb, var(--accent) 10%, var(--surface));
    border: 1px solid var(--line-strong) !important;
    box-shadow: inset 0 1px 0 rgb(255 255 255 / 0.45), 0 1px 4px rgb(0 0 0 / 0.14);
    transition: transform 0.08s, background-color 0.15s, color 0.15s;
  }
  .hit { color: var(--accent) !important; transform: scale(0.9); }
  .dir.hit { transform: scale(0.86); }
  .ok.hit, .back.hit {
    background: var(--accent) !important; color: var(--accent-ink) !important; border-color: var(--accent) !important;
    box-shadow: 0 0 0 3px color-mix(in srgb, var(--accent) 35%, transparent);
  }
  .disabled button { opacity: 0.45; cursor: default; }
  .hint { margin: 0; text-align: center; }
  .err { margin: 0; color: var(--bad); }
  /* a narrow column (a phone on its side): Back goes under the pad */
  @container pad (max-width: 215px) { .controls { --pad: min(clamp(128px, calc(var(--ph, 999px) - 90px), 176px), 100cqw); flex-direction: column; gap: 8px; } .controls .back { width: 100%; } }
  @media (pointer: coarse), (orientation: landscape) and (max-height: 520px) { .hint { display: none; } }
</style>
