<script lang="ts">
  // A message as text: its lines that start with "- " become a list under the sentence before them.
  let { text }: { text: string } = $props();
  const lines = $derived(text.split("\n"));
  const lead = $derived(lines.filter((l) => !l.startsWith("- ")).join(" "));
  const items = $derived(lines.filter((l) => l.startsWith("- ")).map((l) => l.slice(2)));
</script>

<span>{lead}</span>
{#if items.length}<ul class="message-list">
    {#each items as item, i (i)}<li>{item}</li>{/each}
  </ul>{/if}

<style>
  .message-list {
    margin: 4px 0 0;
    padding-left: 20px;
  }
</style>
