<script lang="ts">
  import { untrack } from "svelte";
  import { resolve } from "$app/paths";
  import { goto } from "$app/navigation";
  import AuthorLinks from "./AuthorLinks.svelte";
  import { modArchiveUrl, modReleaseUrl } from "#core/mod/source.ts";
  import { modMaturity } from "#core/mod/manifest.ts";
  import { device } from "#core/contract.ts";
  import { app, localMods } from "#web/app.svelte.ts";
  import { maturityLabel, isGitHubSource, safeModLink, spdxLicenseUrl } from "#web/mod-catalog.ts";
  import { loadModDetails, type ModDetails, type ModDetailsTarget } from "#web/mod-details.ts";
  import { listKnownMods } from "#web/mod-proxy.ts";
  import Icon from "#web/components/Icon.svelte";
  import ModStats from "#web/components/ModStats.svelte";
  import ModAttestations from "#web/components/ModAttestations.svelte";
  import { highlightJson } from "#web/json-highlight.ts";

  let { target }: { target: ModDetailsTarget } = $props();

  let detail = $state<ModDetails | null>(null);
  let loading = $state(true);
  let error = $state("");
  let retry = $state(0);
  const installed = $derived(target.kind === "installed");
  const manifest = $derived(detail?.manifest);
  const licenseUrl = $derived(
    manifest?.license ? spdxLicenseUrl(manifest.license) : null,
  );
  const sourceUrl = $derived(
    detail?.source?.url ?? safeModLink(manifest?.links?.source),
  );
  const github = $derived(isGitHubSource(detail?.source, sourceUrl));
  const homepage = $derived(safeModLink(manifest?.links?.homepage));
  const issues = $derived(safeModLink(manifest?.links?.issues));

  $effect(() => {
    const current = target;
    void retry;
    let active = true;
    loading = true;
    error = "";
    detail = null;
    untrack(() => loadModDetails(current, {
      locals: localMods,
      platform: device.platform,
      firmware: app.fw?.version ?? "",
      listKnownMods,
      loadBundle: () => app.loadBundle(),
      installedSnapshot: () => app.installedSnapshot(),
      currentBundle: () => app.bundle,
    }))
      .then(
        (value) => {
          if (!active) return;
          detail = value;
          if (current.kind === "remote" && !current.tag && value.source && value.tag)
            void goto(resolve("/mod/[host]/[owner]/[repo]/[tag]", {
              host: new URL(value.source.url).hostname, owner: value.source.owner, repo: value.source.repo, tag: value.tag,
            }), { replaceState: true });
        },
        (e) => {
          if (active) error = e instanceof Error ? e.message : String(e);
        },
      )
      .finally(() => {
        if (active) loading = false;
      });
    return () => {
      active = false;
    };
  });
</script>

<svelte:head>
  <title
    >{manifest
      ? `${manifest.name} — tinkerglass`
      : "Mod details — tinkerglass"}</title
  >
</svelte:head>

<section class="wrap stack page">
  <div>
    <a href={installed ? resolve("/app") : resolve("/mods")}>
      ← {installed ? "Back to app" : "All mods"}
    </a>
  </div>
  {#if loading}
    <p role="status" class="muted">Loading mod details…</p>
  {:else if error}
    <div class="card">
      <p role="alert">{error}</p>
      <div><button onclick={() => retry++}>Retry</button></div>
    </div>
  {:else if detail && manifest}
    <header class="card hero">
      <div class="title">
        <h1>{manifest.name}</h1>
        {#if manifest.authors?.length}<p class="muted byline">by <AuthorLinks authors={manifest.authors} /></p>{/if}
      </div>
      <p class="lead">{manifest.summary}</p>
      {#if detail.source && detail.tag && detail.versions?.length}
        <label class="version">Version
          <select value={detail.tag} onchange={(event) => {
            if (!detail?.source) return;
            void goto(resolve("/mod/[host]/[owner]/[repo]/[tag]", {
              host: new URL(detail.source.url).hostname, owner: detail.source.owner, repo: detail.source.repo,
              tag: event.currentTarget.value,
            }));
          }}>
            {#if !detail.versions.some((version) => version.tag === detail?.tag)}
              <option value={detail.tag} disabled>{detail.tag} (not compatible)</option>
            {/if}
            {#each detail.versions as version (version.tag)}
              <option value={version.tag}>{version.version}</option>
            {/each}
          </select>
        </label>
      {/if}
      <div class="badges">
        <ModStats stars={detail.stars} downloads={detail.downloads} attestations={detail.attestations} />
        {#if sourceUrl}<a class="badge link" href={detail.source && detail.tag ? modReleaseUrl(detail.source, detail.tag) : sourceUrl}>
            {#if github}<Icon name="github" size={14} />{/if}
            {github ? "GitHub" : "Source"} ↗
          </a>{/if}
        <span class="badge origin" class:local={detail.origin !== "Remote"}>{detail.origin}</span>
        {#if modMaturity(manifest) !== "stable"}<span class="badge warn">{maturityLabel(modMaturity(manifest))}</span>{/if}
        {#if manifest.web?.panel}<span class="badge">Web panel</span>{/if}
      </div>
      {#if detail.yanked}<p class="note warn" role="alert">
          Yanked: {detail.yanked}
        </p>{/if}
    </header>

    {#if manifest.description}
      <section class="card section">
        <h2>About</h2>
        <p class="description">{manifest.description}</p>
      </section>
    {/if}
    <section class="card section">
      <h2>Mod details</h2>
      <dl>
        <div>
          <dt>Mod ID</dt>
          <dd><code>{manifest.id}</code></dd>
        </div>
        <div>
          <dt>Manifest schema</dt>
          <dd>{manifest.schema}</dd>
        </div>
        {#if manifest.authors?.length}<div>
            <dt>Authors</dt>
            <dd>
              <AuthorLinks authors={manifest.authors} />
            </dd>
          </div>{/if}
        {#if manifest.license}<div>
            <dt>License</dt>
            <dd>
              {#if licenseUrl}<a href={licenseUrl}>
                  {manifest.license}
                </a>{:else}{manifest.license}{/if}
            </dd>
          </div>{/if}
        {#if manifest.schema === 3}<div>
            <dt>SDK compatibility</dt>
            <dd><code>{manifest.sdk}</code></dd>
          </div>{/if}
        {#if manifest.schema === 3}<div>
            <dt>Compatible platforms / firmware</dt>
            <dd>{Object.entries(manifest.platforms).map(([platform, range]) => `${platform} ${range}`).join(", ")}</dd>
          </div>
        {:else if manifest.firmware?.length}<div>
            <dt>Tested firmware</dt>
            <dd>{manifest.firmware.join(", ")}</dd>
          </div>{/if}
        {#if detail.tag}<div>
            <dt>Release tag</dt>
            <dd><code>{detail.tag}</code></dd>
          </div>{/if}
        {#if detail.digest}<div>
            <dt>Archive SHA-256</dt>
            <dd><code>{detail.digest}</code></dd>
          </div>{/if}
        {#if homepage}<div>
            <dt>Homepage</dt>
            <dd><a href={homepage}>{homepage}</a></dd>
          </div>{/if}
        {#if issues}<div>
            <dt>Issues</dt>
            <dd><a href={issues}>{issues}</a></dd>
          </div>{/if}
        {#if manifest.links?.companions?.length}
          <div>
            <dt>Companions</dt>
            <dd>
              {#each manifest.links.companions as companion, i}{i
                  ? ", "
                  : ""}{#if safeModLink(companion.url)}<a
                    href={safeModLink(companion.url) ?? undefined}
                  >
                    {companion.label}
                  </a>{:else}{companion.label}{/if}{/each}
            </dd>
          </div>
        {/if}
      </dl>
      <details class="manifest">
        <summary>Complete manifest</summary>
        <p class="small muted">Includes build, settings, data slots, menu entries and declared links.</p>
        <pre><code>{#each highlightJson(manifest) as token}<span class={token.kind}>{token.text}</span>{/each}</code></pre>
      </details>
    </section>
    {#if manifest.capabilities?.length}
      <section class="card section">
        <h2>Declared behavior</h2>
        <ul>
          {#each manifest.capabilities as capability}<li>
              {capability}
            </li>{/each}
        </ul>
      </section>
    {/if}
    {#if (manifest.requires && Object.keys(manifest.requires).length) || (manifest.conflicts && Object.keys(manifest.conflicts).length)}
      <section class="card section">
        <h2>Compatibility</h2>
        {#if manifest.requires && Object.keys(manifest.requires).length}
          <h3>Requires</h3>
          <ul>
            {#each manifest.schema === 3 ? Object.entries(manifest.requires) : manifest.requires.map( (id) => [id, ""], ) as [id, range]}<li>
                <code>{id}</code>{range ? ` ${range}` : ""}
              </li>{/each}
          </ul>
        {/if}
        {#if manifest.conflicts && Object.keys(manifest.conflicts).length}
          <h3>Conflicts</h3>
          <ul>
            {#each manifest.schema === 3 ? Object.entries(manifest.conflicts) : manifest.conflicts.map( (id) => [id, ""], ) as [id, range]}<li>
                <code>{id}</code>{range ? ` ${range}` : ""}
              </li>{/each}
          </ul>
        {/if}
      </section>
    {/if}
    {#if detail.digest}<ModAttestations digest={detail.digest} archiveUrl={detail.source && detail.tag ? modArchiveUrl(detail.source, detail.tag) : undefined} repoUrl={detail.source?.url} tag={detail.tag} />{/if}
  {/if}
</section>

<style>
  .page {
    max-width: 880px;
    padding-block: 32px 40px;
  }
  .hero,
  .section {
    grid-template-columns: minmax(0, 1fr);
    gap: 14px;
    min-width: 0;
  }
  .hero h1,
  .hero p,
  .section h2,
  .section h3,
  .section p {
    margin: 0;
  }
  .lead {
    font-size: 1.08rem;
  }
  .version { display: grid; gap: 5px; max-width: 280px; font-size: 13px; font-weight: 620; }
  .badges {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 6px;
  }
  .title { display: grid; gap: 4px; }
  .title h1, .byline { margin: 0; }
  .byline { font-size: 13px; }
  .badge.warn { background: var(--warn-soft); color: var(--warn); }
  .badge.origin.local { background: var(--accent-soft); color: var(--accent); }
  .badge {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    padding: 4px 9px;
    border-radius: 6px;
    background: var(--surface-2);
    color: var(--muted);
    font-size: 12px;
    font-weight: 600;
  }
  .link {
    color: var(--accent);
    text-decoration: none;
  }
  .link:hover {
    text-decoration: underline;
  }
  .description {
    white-space: pre-wrap;
  }
  dl {
    display: grid;
    gap: 10px;
    margin: 0;
  }
  dl div {
    display: grid;
    grid-template-columns: minmax(110px, 0.3fr) minmax(0, 1fr);
    gap: 12px;
  }
  dt {
    color: var(--muted);
  }
  dd {
    margin: 0;
    overflow-wrap: anywhere;
  }
  ul {
    margin: 0;
    padding-left: 22px;
  }
  summary { cursor: pointer; color: var(--muted); font-weight: 600; }
  /* not a grid: the details content slot would size its column to the widest manifest line */
  .manifest { min-width: 0; }
  .manifest p { margin: 8px 0 10px; }
  pre {
    box-sizing: border-box;
    width: 100%;
    max-width: 100%;
    margin: 0;
    padding: 16px;
    overflow-x: auto;
    border-radius: 10px;
    background: var(--surface-2);
    font-size: 13px;
  }
  pre code { font-size: inherit; overflow-wrap: normal; }
  .key { color: var(--accent); }
  .string { color: var(--accent-2); }
  .number { color: var(--warn); }
  .literal { color: var(--bad); }
  @media (max-width: 600px) {
    dl div {
      grid-template-columns: 1fr;
      gap: 3px;
    }
  }
</style>
