<script lang="ts">
  import Icon from "./Icon.svelte";
  let { stars = null, downloads = null, attestations = null }: { stars?: number | null; downloads?: number | null; attestations?: number | null } = $props();
</script>

{#if stars !== null}
  <span class="stat" role="img" aria-label={`${stars} ${stars === 1 ? "star" : "stars"}`} title="GitHub stars">
    <span class="star"><Icon name="star" size={14} /></span>{stars}
  </span>
{/if}
{#if downloads !== null}
  <span class="stat" role="img" aria-label={`${downloads} ${downloads === 1 ? "download" : "downloads"} served by this marketplace`} title="Downloads served by this marketplace">
    <Icon name="download" size={14} />{downloads}
  </span>
{/if}
{#if attestations !== null}
  <span class="stat" role="img" aria-label={`${attestations} ${attestations === 1 ? "attestation" : "attestations"}`} title="Build attestations (not verified here)">
    <span class="key"><Icon name="key" size={14} /></span>{attestations}
  </span>
{/if}

<style>
  .stat { display: inline-flex; align-items: center; gap: 4px; padding: 4px 9px; border-radius: 6px;
    background: var(--surface-2); color: var(--muted); font-size: 12px; font-weight: 600; }
  .key { display: inline-flex; color: var(--ok); }
  .star { display: inline-flex; color: #df7a14; }
</style>
