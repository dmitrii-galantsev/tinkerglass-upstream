<script lang="ts">
  import type { LocalPlan, MarketplaceChange, MarketplacePlan } from "#core/mod-plan.ts";
  import { reviewWarnings } from "#web/mod-review.ts";
  import Icon from "./Icon.svelte";

  let { prepared }: { prepared: LocalPlan | MarketplacePlan } = $props();
  const warnings = $derived(reviewWarnings(prepared));
  const names = $derived(new Map(prepared.plan.mods.map(({ manifest }) => [manifest.id, manifest.name])));
  const labels: Record<LocalPlan["changes"][number]["action"] | MarketplaceChange["action"], string> = {
    keep: "Keep", add: "Add", update: "Update", "replace-source": "Change source", migrate: "Migrate",
    remove: "Remove", "add-local": "Add local", "replace-with-local": "Use local",
  };
</script>

<div class="review">
  <div class="review-header">
    <div><span class="eyebrow">Prepared plan</span><h3>Confirm changes</h3></div>
    <span class="small muted mono">{prepared.plan.dir}</span>
  </div>
  {#if warnings.experimental.length}
    <div class="note warn" role="alert">
      <Icon name="alert" />
      <strong>Experimental mods</strong>
      <span>{warnings.experimental.join(", ")} {warnings.experimental.length === 1 ? "is" : "are"} marked experimental and may behave unexpectedly.</span>
    </div>
  {/if}
  {#if warnings.untrusted.length}
    <div class="note warn" role="alert">
      <Icon name="shield" />
      <strong>Review third-party mods</strong>
      <span>{warnings.untrusted.join(", ")} {warnings.untrusted.length === 1 ? "comes" : "come"} from remote releases or ZIP files. Verify their sources; mods run with device privileges.</span>
    </div>
  {/if}
  {#if prepared.changes.length}
    <ul class="changes" aria-label="Planned mod changes">
      {#each prepared.changes as change (change.id)}
        <li class="change">
          <div class="change-head">
            <div class="title"><strong>{names.get(change.id) ?? change.id}</strong><span class="small muted mono">{change.id}</span></div>
            <span class="pill" class:idle={change.action === "keep"} class:warn={change.action === "remove"}
              class:accent={change.action !== "keep" && change.action !== "remove"}>{labels[change.action]}</span>
          </div>
          <div class="versions">
            <span><span class="muted small">Current</span> {change.from?.version ?? "Not installed"}</span>
            <span aria-hidden="true">→</span>
            <span><span class="muted small">Planned</span> {change.to?.version ?? "Removed"}</span>
          </div>
          {#if change.to?.capabilities.length}<p class="small"><strong>Declared behavior:</strong> {change.to.capabilities.join("; ")}</p>{/if}
          {#if change.to?.panel}<p class="small muted">Includes a web panel</p>{/if}
          <details>
            <summary>Source and verification</summary>
            {#each [{ label: "Current", value: change.from }, { label: "Planned", value: change.to }] as item (item.label)}
              {#if item.value}
                <div class="source">
                  <strong>{item.label}</strong>
                  {#if item.value.identity}
                    <span>{item.value.identity.source} · {item.value.identity.tag}</span>
                    <code>sha256:{item.value.identity.sha256}</code>
                  {:else if item.value.localSha256}
                    <span>ZIP file</span><code>sha256:{item.value.localSha256}</code>
                  {:else}
                    <span>{item.label === "Current" ? "Legacy or local source unknown" : "Local directory"}</span>
                  {/if}
                </div>
              {/if}
            {/each}
          </details>
        </li>
      {/each}
    </ul>
  {:else}
    <p class="small muted">No mod changes.</p>
  {/if}
  {#each prepared.plan.warnings as warning}
    <p class="note warn" role="alert">{warning}</p>
  {/each}
</div>

<style>
  .review { display: grid; gap: 14px; padding-top: 6px; border-top: 1px solid var(--line); min-width: 0; }
  .review-header { display: flex; flex-wrap: wrap; align-items: end; justify-content: space-between; gap: 10px; }
  .review-header > div { display: grid; gap: 6px; }
  .review-header .mono { overflow-wrap: anywhere; }
  .changes { display: grid; gap: 10px; list-style: none; padding: 0; margin: 0; }
  .change { display: grid; gap: 10px; min-width: 0; padding: 14px 16px; border: 1px solid var(--line);
    border-radius: var(--r-sm); background: var(--surface-2); overflow-wrap: anywhere; }
  .change-head { display: flex; justify-content: space-between; align-items: flex-start; gap: 10px; }
  .title { display: flex; flex-wrap: wrap; align-items: baseline; gap: 4px 10px; min-width: 0; }
  .versions { display: flex; flex-wrap: wrap; align-items: baseline; gap: 8px; }
  details { font-size: 13px; border-top: 1px solid var(--line-strong); padding-top: 8px; }
  summary { color: var(--muted); }
  .source { display: grid; gap: 3px; padding-top: 8px; }
  code { overflow-wrap: anywhere; }
</style>
