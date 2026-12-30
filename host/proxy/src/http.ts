export class ProxyError extends Error {
  readonly status: number;
  readonly transient: boolean;
  constructor(status: number, message: string, transient = false) {
    super(message);
    this.status = status;
    this.transient = transient;
  }
}

export interface Fetched {
  status: number;
  headers: Headers;
  body: Uint8Array;
  url: string;
}

export interface GetOptions {
  fetch: typeof fetch;
  signal: AbortSignal;
  timeoutMs: number;
  accept: string;
  allowedOrigin: (origin: string) => boolean;
  /** sent to the first hop only; redirect targets never see it */
  auth?: [name: string, value: string];
  max: number;
  limitStatus: number;
}

export const MAX_REDIRECTS = 5;

export function checkUrl(input: string | URL): URL {
  let url: URL;
  try { url = new URL(input); } catch { throw new ProxyError(502, "invalid upstream URL"); }
  if (url.protocol !== "https:" || url.username || url.password) throw new ProxyError(502, "upstream URL must be HTTPS without credentials");
  return url;
}

async function readLimited(response: Response, max: number, limitStatus: number): Promise<Uint8Array> {
  const length = response.headers.get("content-length");
  if (length && /^\d+$/.test(length) && Number(length) > max) {
    await response.body?.cancel();
    throw new ProxyError(limitStatus, "upstream response exceeds size limit");
  }
  if (!response.body) return new Uint8Array();
  const reader = response.body.getReader();
  const chunks: Uint8Array[] = [];
  let size = 0;
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      size += value.length;
      if (size > max) throw new ProxyError(limitStatus, "upstream response exceeds size limit");
      chunks.push(value);
    }
  } finally {
    await reader.cancel().catch(() => {});
  }
  const body = new Uint8Array(size);
  let offset = 0;
  for (const chunk of chunks) { body.set(chunk, offset); offset += chunk.length; }
  return body;
}

/** HTTPS GET with manual redirects and one deadline covering every hop and the body. */
export async function httpGet(input: string | URL, o: GetOptions): Promise<Fetched> {
  const timer = new AbortController();
  const timeout = setTimeout(() => timer.abort(new Error("upstream deadline exceeded")), o.timeoutMs);
  const signal = AbortSignal.any([o.signal, timer.signal]);
  try {
    let url = checkUrl(input);
    if (!o.allowedOrigin(url.origin)) throw new ProxyError(502, "upstream host is not allowed");
    for (let hop = 0; ; hop++) {
      const headers: Record<string, string> = { accept: o.accept, "user-agent": "tinkerglass-mod-proxy" };
      if (hop === 0 && o.auth) headers[o.auth[0]] = o.auth[1];
      const response = await o.fetch(url.href, { headers, redirect: "manual", credentials: "omit", signal });
      if (response.status >= 300 && response.status < 400 && response.headers.has("location")) {
        await response.body?.cancel();
        if (hop >= MAX_REDIRECTS) throw new ProxyError(502, "too many upstream redirects");
        const redirected = checkUrl(new URL(response.headers.get("location")!, url));
        if (!o.allowedOrigin(redirected.origin)) throw new ProxyError(502, "upstream redirect host is not allowed");
        url = redirected;
        continue;
      }
      const body = await readLimited(response, o.max, o.limitStatus);
      return { status: response.status, headers: response.headers, body, url: url.href };
    }
  } catch (error) {
    if (error instanceof ProxyError) throw error;
    throw new ProxyError(502, o.signal.aborted ? "proxy is shutting down" : signal.aborted ? "upstream deadline exceeded" : "cannot reach upstream", true);
  } finally {
    clearTimeout(timeout);
  }
}
