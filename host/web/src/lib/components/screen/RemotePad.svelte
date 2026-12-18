<script lang="ts">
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
</script>

<svelte:window onkeydown={onKeydown} />

<div class="padwrap">
  <div class="controls" class:disabled>
    <button class="back" class:hit={pressed === "BACK"} type="button" onclick={() => void press("BACK")}
      aria-label="Back" title="Back (Backspace)">
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 14 4 9l5-5" /><path d="M4 9h10.5a5.5 5.5 0 0 1 0 11H11" /></svg>
    </button>
    <div class="pad" role="group" aria-label="Goggles buttons">
      <button class="dir up" class:hit={pressed === "UP"} type="button" onclick={() => void press("UP")} aria-label="Up" title="Up">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 15 6-6 6 6" /></svg>
      </button>
      <button class="dir right" class:hit={pressed === "RIGHT"} type="button" onclick={() => void press("RIGHT")} aria-label="Right" title="Right">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m9 6 6 6-6 6" /></svg>
      </button>
      <button class="dir down" class:hit={pressed === "DOWN"} type="button" onclick={() => void press("DOWN")} aria-label="Down" title="Down">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m6 9 6 6 6-6" /></svg>
      </button>
      <button class="dir left" class:hit={pressed === "LEFT"} type="button" onclick={() => void press("LEFT")} aria-label="Left" title="Left">
        <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m15 6-6 6 6 6" /></svg>
      </button>
      <button class="ok" class:hit={pressed === "OK"} type="button" onclick={() => void press("OK")} aria-label="OK" title="OK (Enter)">OK</button>
    </div>
  </div>
  <p class="hint small muted">Arrow keys, Enter and Backspace work when the pad has focus.</p>
  {#if error}<p class="small err" role="alert">{error}</p>{/if}
</div>

<style>
  .padwrap { display: grid; gap: 10px; justify-items: start; }
  .controls { --pad: 138px; display: flex; align-items: center; gap: 18px; }
  .controls button { padding: 0; border: 0; color: var(--ink); background: none; cursor: pointer; min-height: 0; }
  .controls button:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
  .controls svg { fill: none; stroke: currentColor; stroke-width: 2.2; stroke-linecap: round; stroke-linejoin: round; }
  .back {
    width: calc(var(--pad) * 0.42); height: calc(var(--pad) * 0.42); border-radius: 50%;
    display: grid; place-items: center; margin-bottom: 4px; color: var(--ink);
    background: var(--surface-2); border: 1px solid var(--line-strong);
    box-shadow: 0 2px 6px rgb(6 50 52 / 0.12), inset 0 1px 0 rgb(255 255 255 / 0.35);
    transition: transform 0.08s, color 0.15s, background-color 0.15s;
  }
  .back svg { width: 46%; height: 46%; }
  .pad {
    position: relative; width: var(--pad); height: var(--pad); border-radius: 50%;
    background: radial-gradient(circle at 50% 38%, color-mix(in srgb, var(--ink) 8%, transparent), transparent 62%), var(--surface-2);
    border: 1px solid var(--line-strong);
    box-shadow: 0 6px 16px rgb(6 50 52 / 0.14), inset 0 1px 0 rgb(255 255 255 / 0.28);
  }
  .dir {
    position: absolute; width: 34%; height: 34%; display: grid; place-items: center; border-radius: var(--r-sm);
    transition: transform 0.08s, color 0.15s;
  }
  .dir svg { width: 62%; height: 62%; }
  .dir:hover { color: var(--accent); }
  .up { top: 2%; left: 33%; }
  .down { bottom: 2%; left: 33%; }
  .left { left: 2%; top: 33%; }
  .right { right: 2%; top: 33%; }
  .ok {
    position: absolute; inset: 31%; border-radius: 50%; display: grid; place-items: center;
    font: 720 13px/1 var(--f-ui); letter-spacing: 0.02em; color: var(--ink);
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
  .hint { margin: 0; }
  .err { margin: 0; color: var(--bad); }
  @media (max-width: 600px) {
    .controls { --pad: 150px; }
  }
</style>
