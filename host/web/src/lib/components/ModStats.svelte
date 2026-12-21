<script lang="ts">
  import Icon from "./Icon.svelte";
  import VerifiedBadge from "./VerifiedBadge.svelte";
  import { isTrusted, trustReason, type ModTrust } from "#core/mod/trust.ts";
  let { stars = null, downloads = null, attestations = null, trust }: {
    stars?: number | null; downloads?: number | null; attestations?: number | null; trust?: ModTrust;
  } = $props();
  const trusted = $derived(!!trust && isTrusted(trust));
  const reason = $derived(trust ? trustReason(trust, attestations) : "Build attestations (not verified here)");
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
  <span class="stat" role="img" aria-label={`${attestations} ${attestations === 1 ? "attestation" : "attestations"}. ${reason}`} title={reason}>
    <span class="trust" class:ok={trusted}><VerifiedBadge size={16} /></span>{attestations}
  </span>
{/if}

<style>
  .stat { display: inline-flex; align-items: center; gap: 4px; padding: 1px 6px; border: 1px solid var(--line2);
    color: var(--tx2); font: 500 var(--f-xs)/1.5 var(--f-mono); }
  .trust { display: inline-flex; color: var(--muted); }
  .trust.ok { color: var(--ok); }
  .star { display: inline-flex; color: var(--acc); }
</style>
