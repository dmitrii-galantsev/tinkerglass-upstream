# Mod proxy

Machine-readable API: [OpenAPI 3.1 JSON](../contract/mod-proxy.openapi.json). Set the server URL to include any deployment prefix.

A pull-through cache and CORS proxy for github.com mod releases. The web app and the CLI
share one catalog: release identity, SHA-256, `mod.json`, download counts, stars and attestation bundles.

It is not an authority: no per-user auth, no signature verification. Whoever runs it can substitute releases, so clients
validate archives themselves (`readModRelease`, the same code as install). Attestations are checked for structure and
subject digest only; neither the proxy nor clients verify their signatures.

It fetches releases only from GitHub repositories with the `tinkerglass-mod` topic and serves only complete, valid mod
releases. Before each upstream release lookup (including blob recovery), it checks the repository's topics; missing topics
give HTTP 422 with instructions to add the topic in GitHub's About settings, without fetching or caching release assets.
Already cached archives remain available offline. The topic is an opt-in label, not authentication or publisher verification.

## Running

```sh
./tg mod proxy [--proxy-port=8787] [--host=127.0.0.1] [--proxy-dir=<dir>] [--proxy-config=<file>]
node host/proxy/src/main.ts [--port=8787] [--host=127.0.0.1] [--dir=<dir>] [--config=<file>] [--prefix=<path>]
```

- Prints `mod proxy at <url>/mods`. SIGINT/SIGTERM cancel outstanding requests, drain the refresh and exit 0.
- `tg web` starts one on a free loopback port; `tg mod fetch` and `tg mod list` use a short-lived one. `--mod-proxy=<url>` points them at a
  running proxy instead.
- Default dir: `$XDG_CACHE_HOME/tinkerglass/mods` (unset or relative: `~/.cache/tinkerglass/mods`).
- Binds loopback by default. The proxy has no client authentication. Anyone who can reach it can announce arbitrary
  repository paths, trigger metadata lookups and fetches for topic-tagged repositories using configured GitHub tokens,
  and list or download cached private releases those tokens can read. Startup logs a warning when GitHub tokens are
  configured. Keep a token-enabled proxy on a trusted network; do not expose it publicly if private releases must remain private.
- `--prefix` serves under a path; everything else is a 404 JSON.
- In code: `serveProxy()` (`host/proxy/src/server.ts`) over HTTP, or `createProxy()` and `handle(Request)` for tests. `fetch`,
  clock, env and log are injectable.

## HTTP API

Every response has CORS headers (origin `*`; methods `GET, HEAD, POST, OPTIONS`; exposed `content-length, etag, x-mod-tag,
x-mod-sha256, x-mod-release-id, x-mod-asset-id, retry-after`); `OPTIONS` answers 204. JSON responses are `cache-control: no-store`; errors are `{ "error": msg }`.

`<forge>` is the host. `<path>` is owner plus repository. The literal segment `-` ends it, so any repository name is
unambiguous. Routes remain host-keyed so other adapters can be added later; only `github.com` is supported now.
`<tag>` is a stable SemVer tag (optional `v`, at most 64 characters) or `latest`.

| Route | Result |
|---|---|
| `GET /mods` | `{ mods: Mod[] }`, downloads descending, then URL |
| `GET /mods/<forge>/<path>` | one `Mod`; 404 if never seen (no forge contact) |
| `POST /mods/<forge>/<path>[?tag=<tag>]` | announce: fetch, verify and cache now (default latest); returns the `Mod`; explicitly yanked tags and yanked mods return 410 |
| `GET\|HEAD /mods/<forge>/<path>/-/releases/<tag>/archive` | the zip |
| `GET /attestations/sha256/<digest>` | stored bundles for a cached artifact |
| `POST /attestations/sha256/<digest>` | add bundles (needs `uploadToken`) |
| `GET /health` | `{ "status": "ok" }` |

Archive responses carry `application/zip`, `etag: "sha256-<digest>"` (`If-None-Match` gives 304), `x-mod-tag` (the resolved
tag), `x-mod-sha256`, `x-mod-release-id` and `x-mod-asset-id`. All archives require cache revalidation so yanks take effect. Every served
non-HEAD, non-304 response counts as a download.
Counts are local to this proxy and do not include GitHub downloads or downloads through other proxies.

| Status | Cause |
|---|---|
| 400 | bad path, tag or body; nested owner; `/` inside a decoded segment |
| 401 | upload without a valid token |
| 404 | unsupported host; unknown release, mod or digest; uploads disabled |
| 405 | method not allowed |
| 410 | yanked |
| 413 | archive, upload or attestation bundle over the limit |
| 422 | repository missing the `tinkerglass-mod` topic; not a valid mod release; invalid bundle |
| 429 | per-IP upstream request limit reached; `Retry-After` gives seconds until retry |
| 502 | release changed upstream; GitHub returned a different tag; GitHub unreachable and nothing cached |

### Data

- **Mod:** `url`, `firstSeen`, `lastSeen`, `downloads`, `stars`
  (number or null), `latest?`, `yanked?`, `releases[]` (newest first).
- **Release:** `tag`, `releaseId`, `assetId`, `sha256`, `size`, `manifest` (the release's `mod.json`), `firstSeen`,
  `downloads`, `attestations` (bundle count), `yanked?`.
- **Attestation set:** `{ sha256, bundles: [...], githubIds: [...], github: { checkedAt, error? } | null }`; `github` is null until a GitHub
  lookup ran. `githubIds[i]` is GitHub's attestation id for `bundles[i]` (taken from the bundle URL, so null for uploads and
  bundles stored before it was recorded; a later announce fills it in), the page is `https://github.com/<owner>/<repo>/attestations/<id>`.

## Releases

- A release has exactly one `tinkerglass-mod.zip` asset and is validated like an install.
- Size: rejected if the GitHub-reported size exceeds `maxArchiveBytes`, enforced while streaming, and checked against the
  reported size and digest when present. Cache hits obey the current limit. Upstream JSON is limited to 2 MiB.
- Identity pin: per tag, recorded release IDs, archive digest and size do not change. A mismatch is a 502.
- Repository moves are rejected; select the new repository explicitly.
- Prereleases and drafts are rejected.
- Yanked releases answer 410 and stay listed, marked.

## Storage and caching

- `<dir>/db.sqlite` (WAL): metadata. `<dir>/sha256/<digest>`: archives. `<dir>/bundles/<id>`: bundles (id is the SHA-256 of
  the canonical JSON). Blobs are immutable, written as temp file plus rename.
- Cached archives stream from disk with HTTP backpressure. Digest checks stream asynchronously and are reused while
  device, inode, size, mtime and ctime stay unchanged. A missing or corrupt blob is logged and downloaded again, and must
  match the recorded digest. New upstream archives are still buffered for release validation.
- `latest` is reused for 300 s, then the forge is asked; announce always asks.
- Each explicitly requested or announced tag is cached independently and remains in `releases[]`; the proxy does not
  enumerate a repository's historical releases.
- Concurrent identical resolves, downloads and lookups share one operation.
- If the forge fails and the release is cached, the cache is served.

## GitHub

The API is `https://api.github.com`. Authentication uses `Authorization: Bearer`.

- HTTPS only, no URL credentials, at most 5 manual redirects, 60 s deadline per request including the body.
- Fetches and redirects are limited to GitHub/API origins and GitHub release-asset origins.
- Tokens go only to GitHub site and API origins; redirect targets are fetched without auth.
- Tokens come from `TG_PROXY_TOKEN_GITHUB_COM` or `GITHUB_TOKEN`, in that order. They are never logged or returned.

## Configuration

A JSON object read once at startup. Unknown keys are rejected; all keys are optional.

| Key | Default |
|---|---|
| `yanked` | `[]`; entries `{ source, tag?, reason? }`, no `tag` yanks the whole mod |
| `refreshSeconds` | 3600; 0 disables refresh; maximum 2147483 |
| `maxArchiveBytes` | `device.limits.ram_bytes` (also the maximum) |
| `uploadToken` | unset disables uploads (404); `TG_PROXY_UPLOAD_TOKEN` also works |
| `requestsPerMinute` | 5; positive integer, per client IP |
| `trustedProxies` | `[]`; exact IP addresses allowed to supply `CF-Connecting-IP` |

### Rate limiting and Cloudflare Tunnel

The HTTP server permits five upstream-triggering requests per client IP per 60-second window.
Announcements always count; archive requests count when they need an upstream release lookup or blob recovery.
A request counts once even if it needs both. Failed upstream requests also count. Cache-only reads, catalog and attestation
reads, health checks and CORS preflights do not count. Background star refresh is independent of visitor requests.
Excess requests receive HTTP 429 with an actionable error and `Retry-After`; they make no upstream request.
Counters are per process, reset on restart, expire automatically, and track at most 10,000 IPs. At capacity, new IPs
receive 429 rather than evicting active counters.

By default the socket peer identifies the client; forwarded headers are ignored. For a `cloudflared` tunnel connecting
to the proxy on the same host, use:

```json
{
  "requestsPerMinute": 5,
  "trustedProxies": ["127.0.0.1", "::1"]
}
```

Only peers listed in `trustedProxies` may supply `CF-Connecting-IP`; malformed values are rejected.
`X-Forwarded-For` is never trusted. Keep the proxy bound to loopback and have the tunnel forward to it.
If the tunnel runs on another host or container, list its actual socket peer IP instead; do not trust arbitrary clients.
In-process `handle(Request, remoteAddress)` callers must supply the actual peer IP to enable this limit.
This is not authentication, a disk quota, or a global GitHub API quota.

## Refresh

Every `refreshSeconds`, the proxy updates stars for cached repositories in the background. Failures are logged and
retried next cycle, retaining the last value. The proxy does not search for repositories; announce them explicitly.

## Attestations

- Bundles belong to an artifact digest and are shared by every release with it. Duplicates (canonical hash) are stored once.
- Every bundle, fetched or uploaded, must have a basic Sigstore bundle shape and a subject digest equal to the artifact
  digest. There is no signature, certificate or identity check: acceptance means "attests this digest".
- Bundles are only ever added. Empty results, errors and 404 never remove any. At most 100 per digest.
- `GET /attestations/sha256/<digest>?after=` returns one bundle and a `next` cursor; repeat with that cursor until
  `next` is null. Without `after`, the endpoint returns the whole set.
- **GitHub fetch** runs on first cache of a digest and on announce, never on archive or listing
  requests. It reads inline bundles and expiring `bundle_url`s (downloaded immediately, without a token), with at most 10
  pages, 100 bundles and 1 MiB per lookup. URL-only bundles must be HTTPS `.json.sn` files on
  `tmaproduction.blob.core.windows.net`; they use raw Snappy block encoding. Compressed and expanded data are each limited
  to 1 MiB. Exceeding a limit, or a pagination loop, fails the whole lookup with nothing stored.
  `github.checkedAt` (and `error`) is recorded, and a failure never blocks serving the archive.
- **Upload:** `POST /attestations/sha256/<digest>` with `Authorization: Bearer <uploadToken>`. The digest must belong to a
  cached, non-yanked release (404 / 410). The body is one bundle or an array, at most 1 MiB (413). All-or-nothing: any invalid
  bundle gives 422. Idempotent. Returns the attestation set.

## Security

- Non-mod content is rejected before caching; storage is content-addressed with a digest recheck on read.
- Blob names are hex digests only; path segments are validated.
- Logs go to stderr, one line per event, without secrets.

## Tests

`host/proxy/test/proxy.test.ts` (run with `pnpm test`); client behaviour is covered in `host/core/test/mod-proxy.test.ts`.
