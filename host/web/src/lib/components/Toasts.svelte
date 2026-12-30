<script lang="ts">
  import { toasts } from "#web/toast.svelte.ts";
  import Icon from "./Icon.svelte";
</script>

{#if toasts.items.length}
  <div class="toasts" role="status" aria-live="polite" aria-atomic="false">
    {#each toasts.items as t (t.id)}
      <div class="toast {t.tone}" role={t.tone === "bad" ? "alert" : "status"}>
        <Icon name={t.tone === "bad" ? "alert" : "check"} size={16} />
        <span>{t.text}</span>
        <button class="x" onclick={() => toasts.dismiss(t.id)} aria-label="Dismiss notification"><Icon name="close" size={14} /></button>
      </div>
    {/each}
  </div>
{/if}

<style>
  .toasts { position: fixed; right: max(16px, env(safe-area-inset-right, 0px)); bottom: max(16px, env(safe-area-inset-bottom, 0px)); z-index: 30;
    display: grid; gap: 8px; justify-items: end; pointer-events: none; max-width: min(420px, calc(100vw - 32px)); }
  .toast { pointer-events: auto; display: flex; align-items: flex-start; gap: 9px; padding: 10px 10px 10px 13px;
    border-radius: var(--r-sm); border: 1px solid var(--line-strong); background: var(--surface); color: var(--ink);
    box-shadow: var(--shadow-lg); font-size: 13.5px; line-height: 1.4; animation: toast-in 0.18s ease-out; max-width: 100%; }
  .toast :global(svg:first-child) { flex: none; margin-top: 2px; color: var(--ok); }
  .toast.bad { border-color: color-mix(in srgb, var(--bad) 45%, var(--line)); background: var(--bad-soft); }
  .toast.bad :global(svg:first-child) { color: var(--bad); }
  .toast span { min-width: 0; overflow-wrap: anywhere; }
  .toast .x { background: none; border: 0; color: var(--muted); padding: 3px; min-height: 26px; min-width: 26px; border-radius: 6px; }
  .toast .x:hover { color: var(--ink); background: var(--surface-2); }
  @keyframes toast-in { from { opacity: 0; transform: translateY(6px); } to { opacity: 1; transform: none; } }
  @media (max-width: 600px) {
    .toasts { left: max(12px, env(safe-area-inset-left, 0px)); right: max(12px, env(safe-area-inset-right, 0px)); bottom: max(12px, env(safe-area-inset-bottom, 0px)); justify-items: stretch; max-width: none; }
    .toast .x { min-height: 40px; min-width: 40px; }
  }
  @media (prefers-reduced-motion: reduce) { .toast { animation: none; } }
</style>
