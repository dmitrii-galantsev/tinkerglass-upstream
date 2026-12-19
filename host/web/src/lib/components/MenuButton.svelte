<script lang="ts">
  // The site's menu as one icon button, for a phone on its side where the header is hidden on the screen pages.
  import { resolve } from "$app/paths";
  import Icon from "./Icon.svelte";

  let open = $state(false);
  const items = [
    { href: "/app", label: "App" },
    { href: "/", label: "Install" },
    { href: "/connect", label: "Connect" },
    { href: "/mods", label: "Mods" },
    { href: "/screen", label: "Screen" },
    { href: "/about", label: "About" },
  ] as const;
</script>

<svelte:window onkeydown={(e) => { if (e.key === "Escape") open = false; }} />

<span class="menu">
  <button type="button" class="menu-btn" aria-label="Menu" aria-expanded={open} aria-haspopup="true" onclick={() => (open = !open)}>
    <Icon name="menu" size={20} />
  </button>
  {#if open}
    <button type="button" class="scrim" tabindex="-1" aria-hidden="true" onclick={() => (open = false)}></button>
    <nav class="sheet" aria-label="Site">
      {#each items as it (it.href)}
        <a href={resolve(it.href)} onclick={() => (open = false)}>{it.label}</a>
      {/each}
    </nav>
  {/if}
</span>

<style>
  .menu { display: none; flex: none; }
  .menu-btn { min-width: 44px; min-height: 44px; padding: 0; }
  .scrim { position: fixed; inset: 0; z-index: 29; min-height: 0; padding: 0; border: 0; border-radius: 0; background: transparent; cursor: default; }
  .sheet {
    position: fixed; z-index: 30; left: max(8px, env(safe-area-inset-left, 0px)); top: max(8px, env(safe-area-inset-top, 0px));
    display: grid; min-width: 180px; padding: 4px; background: var(--surface); border: 1px solid var(--line-strong);
    border-radius: var(--r); box-shadow: var(--shadow-lg);
  }
  .sheet a { display: flex; align-items: center; min-height: 44px; padding: 0 14px; border-radius: 8px; color: var(--ink); text-decoration: none; font-weight: 620; font-size: 16px; }
  .sheet a:hover { background: var(--accent-soft); color: var(--accent); }
  @media (orientation: landscape) and (max-height: 520px) { .menu { display: inline-flex; } }
</style>
