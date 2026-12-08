<script lang="ts">
  import Icon from "./Icon.svelte";
  import { loadAttestations } from "#web/mod-proxy.ts";
  import { decodeStatement, GITHUB_ACTIONS_ISSUER, verifyAttestation, type AttestationStatement, type AttestationVerdict } from "#core/sigstore.ts";
  import { predicateLabel, provenanceView } from "#web/attestation-view.ts";
  import { highlightJson } from "#web/json-highlight.ts";

  type Item = { statement: AttestationStatement; verdict: AttestationVerdict; githubId?: number };
  let { digest, archiveUrl, repoUrl, tag }: { digest: string; archiveUrl?: string; repoUrl?: string; tag?: string } = $props();
  let items = $state<Item[]>([]);
  let loading = $state(true);
  let error = $state("");

  $effect(() => {
    const current = digest;
    let active = true;
    loading = true; error = ""; items = [];
    loadAttestations(current)
      .then((bundles) => Promise.all(bundles.map(async ({ bundle, githubId }): Promise<Item> => ({
        statement: decodeStatement(bundle), verdict: await verifyAttestation(bundle, current, repoUrl && tag ? { issuer: GITHUB_ACTIONS_ISSUER, repository: repoUrl, ref: `refs/tags/${tag}` } : undefined),
        ...(githubId !== undefined ? { githubId } : {}),
      }))))
      .then((value) => { if (active) items = value; },
        (e) => { if (active) error = e instanceof Error ? e.message : String(e); })
      .finally(() => { if (active) loading = false; });
    return () => { active = false; };
  });

  const when = (date: Date) => date.toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" });
</script>

<section class="card section">
  <h2>Attestations</h2>
  {#if loading}<p class="small muted" role="status">Loading and verifying attestations…</p>
  {:else if error}<p role="alert">{error}</p>
  {:else if !items.length}<p class="small muted">No attestations are stored for this archive.</p>
  {:else}
    <p class="small muted">
      Verified in this browser against the Sigstore public-good trust root: the signature, the certificate chain, the
      transparency log entry, and that GitHub Actions signed it for this repository and release tag. This shows who built the archive and from what, not that the mod is safe.
    </p>
    {#each items as { statement, verdict, githubId }, i (i)}
      {@const view = provenanceView(statement, verdict.identity)}
      <article class="att" class:failed={!verdict.verified}>
        <header>
          {#if verdict.verified}
            <span class="verdict ok" title="Signature, certificate chain and transparency log verified">
              <Icon name="seal" size={14} /> Verified
            </span>
          {:else}
            <span class="verdict bad"><Icon name="alert" size={14} /> Not verified</span>
          {/if}
          <h3>{predicateLabel(statement.predicateType)}</h3>
          {#if repoUrl}<a class="gh" href={githubId ? `${repoUrl}/attestations/${githubId}` : `${repoUrl}/attestations`}
            title={githubId ? "Open this attestation on GitHub" : "Open the repository's attestations on GitHub"}><Icon name="github" size={14} /> View on GitHub ↗</a>{/if}
        </header>
        {#if !verdict.verified}<p class="reason" role="alert">{verdict.error}</p>{/if}

        <div class="panes">
          {#if view.repo}
            <section class="pane">
              <h4>Source</h4>
              <a class="ref" href={view.repo.url}><Icon name="github" size={16} /> {view.repo.name}</a>
              <div class="chips">
                {#if view.ref}
                  {#if view.ref.url}<a class="chip" href={view.ref.url} title={`Open ${view.ref.kind} on GitHub`}><span class="kind">{view.ref.kind}</span> {view.ref.name}</a>
                  {:else}<span class="chip"><span class="kind">{view.ref.kind}</span> {view.ref.name}</span>{/if}
                {/if}
                {#if view.commit}
                  {#if view.commit.url}<a class="chip" href={view.commit.url} title="Open commit on GitHub"><span class="kind">commit</span> <span class="mono">{view.commit.short}</span></a>
                  {:else}<span class="chip"><span class="kind">commit</span> <span class="mono">{view.commit.short}</span></span>{/if}
                {/if}
                {#if view.visibility}<span class="chip"><span class="kind">visibility</span> {view.visibility}</span>{/if}
              </div>
            </section>
          {/if}

          {#each statement.subjects as subject}
            <section class="pane">
              <h4>Subject</h4>
              {#if archiveUrl && subject.sha256 === digest}<a class="ref" href={archiveUrl} title="Download"><Icon name="file" size={16} /> {subject.name ?? "archive"}</a>
              {:else}<span class="ref"><Icon name="file" size={16} /> {subject.name ?? "archive"}</span>{/if}
              <div class="chips"><span class="chip hash" title="SHA-256"><span class="kind">sha256</span> <span class="mono">{subject.sha256}</span></span></div>
            </section>
          {/each}

          {#if view.workflow || view.run || view.trigger || view.runner}
            <section class="pane">
              <h4>Build by</h4>
              {#if view.workflow}
                {#if view.workflow.url}<a class="ref mono" href={view.workflow.url}>{view.workflow.name}</a>
                {:else}<span class="ref mono">{view.workflow.name}</span>{/if}
              {/if}
              <div class="chips">
                {#if view.trigger}<span class="chip" title="Triggering event"><span class="kind">trigger</span> {view.trigger}</span>{/if}
                {#if view.runner}<span class="chip" class:warn={view.runner.selfHosted}><span class="kind">runner</span> {view.runner.label}</span>{/if}
                {#if view.buildType}<span class="chip"><span class="kind">type</span> {view.buildType}</span>{/if}
                {#if view.run}<a class="chip" href={view.run.url}><span class="kind">run</span> {view.run.label} ↗</a>{/if}
              </div>
            </section>
          {/if}

          {#if view.signer || view.issuer || verdict.identity?.subject}
            <section class="pane">
              <h4>Signed by</h4>
              {#if view.signer}<a class="ref mono" href={view.signer.url}>{view.signer.name}</a>
              {:else if verdict.identity?.subject}<span class="ref">{verdict.identity.subject}</span>{/if}
              <div class="chips">
                {#if view.signer}<span class="chip" title="Version (commit or tag) of the signing workflow"><span class="kind">version</span> <span class="mono">{view.signer.version.length > 20 ? view.signer.version.slice(0, 7) : view.signer.version}</span></span>{/if}
                {#if view.issuer}<span class="chip" title="Identity provider that vouched for the signer"><span class="kind">issuer</span> {view.issuer}</span>{/if}
                {#if verdict.signedAt}<span class="chip"><span class="kind">signed</span> <time datetime={verdict.signedAt.toISOString()}>{when(verdict.signedAt)}</time></span>{/if}
                {#if verdict.logIndex !== undefined}<a class="chip" href={`https://search.sigstore.dev/?logIndex=${verdict.logIndex}`}
                  title="Look up the signature in the Rekor transparency log"><span class="kind">log</span> {verdict.logIndex} ↗</a>{/if}
              </div>
            </section>
          {/if}
        </div>

        <details>
          <summary>Statement</summary>
          <pre><code>{#each highlightJson(statement.predicate) as token}<span class={token.kind}>{token.text}</span>{/each}</code></pre>
        </details>
      </article>
    {/each}
  {/if}
</section>

<style>
  .att { display: grid; grid-template-columns: minmax(0, 1fr); gap: 14px; padding: 16px; border: 1px solid var(--line); border-radius: var(--r); background: var(--surface); min-width: 0; }
  .att.failed { border-color: color-mix(in srgb, var(--warn) 50%, var(--line)); }
  header { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
  h3 { font-size: 15px; }
  .verdict { display: inline-flex; align-items: center; gap: 4px; padding: 4px 9px; border-radius: 6px; font-size: 12px; font-weight: 600; }
  .verdict.ok { background: var(--ok-soft); color: var(--ok); }
  .verdict.bad { background: var(--warn-soft); color: var(--warn); }
  .gh { display: inline-flex; align-items: center; gap: 5px; margin-left: auto; color: var(--accent); font-size: 12.5px; font-weight: 600; text-decoration: none; }
  .gh:hover { text-decoration: underline; }
  .reason { margin: 0; color: var(--warn); font-size: 13px; }
  .panes { display: grid; gap: 10px; }
  .pane { display: grid; align-content: start; gap: 8px; min-width: 0; padding: 12px 14px; border-radius: var(--r-sm); background: var(--surface-2); }
  h4 { margin: 0; color: var(--muted); font-size: 11px; font-weight: 700; letter-spacing: 0.07em; text-transform: uppercase; }
  .ref { display: inline-flex; align-items: center; gap: 6px; min-width: 0; font-weight: 600; font-size: 13.5px; overflow-wrap: anywhere; }
  a.ref { color: var(--accent); text-decoration: none; }
  a.ref:hover { text-decoration: underline; }
  .mono, code { font-family: var(--f-mono); }
  .chips { display: flex; flex-wrap: wrap; gap: 6px; }
  .chip { display: inline-flex; align-items: center; gap: 5px; padding: 3px 8px; border-radius: 6px; border: 1px solid var(--line);
    background: var(--surface); color: var(--ink); font-size: 12px; font-weight: 600; text-decoration: none; }
  a.chip { color: var(--accent); }
  a.chip:hover { border-color: var(--line-strong); }
  .chip.warn { color: var(--warn); background: var(--warn-soft); border-color: transparent; }
  .kind { color: var(--muted); font-weight: 500; }
  .small { margin: 0; font-size: 12.5px; }
  summary { cursor: pointer; color: var(--muted); font-size: 13px; font-weight: 600; }
  .chip.hash { overflow-wrap: anywhere; word-break: break-all; }
  details { min-width: 0; }
  pre { box-sizing: border-box; width: 100%; max-width: 100%; margin: 8px 0 0; padding: 14px; overflow-x: auto; border-radius: 10px; background: var(--surface-2); font-size: 12px; }
  pre code { font-size: inherit; overflow-wrap: normal; }
  .key { color: var(--accent); }
  .string { color: var(--accent-2); }
  .number { color: var(--warn); }
  .literal { color: var(--bad); }
</style>
