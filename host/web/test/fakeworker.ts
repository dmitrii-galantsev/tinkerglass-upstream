// A service worker scope in Node: Map-backed CacheStorage, a fetch that serves given files,
// and event dispatch that waits for waitUntil/respondWith like the browser does.
import type { WorkerScope } from "../src/lib/offline.ts";

class FakeCache {
  entries = new Map<string, Response>();
  async put(req: RequestInfo | URL, res: Response) {
    this.entries.set(String(req instanceof Request ? req.url : req), res);
  }
  async match(req: RequestInfo | URL) {
    return this.entries.get(String(req instanceof Request ? req.url : req))?.clone();
  }
}

class FakeCaches {
  stores = new Map<string, FakeCache>();
  async open(name: string) {
    if (!this.stores.has(name)) this.stores.set(name, new FakeCache());
    return this.stores.get(name)!;
  }
  async keys() {
    return [...this.stores.keys()];
  }
  async delete(name: string) {
    return this.stores.delete(name);
  }
  async has(name: string) {
    return this.stores.has(name);
  }
}

type Listener = (e: never) => void;

/** `files(url)`: the network's answer for a URL (null: 404). */
export function fakeWorker(scriptUrl: string, files: (url: string) => BodyInit | null) {
  const listeners = new Map<string, Listener[]>();
  const caches = new FakeCaches();
  const state = { requests: [] as Request[], skipped: 0, claimed: 0, online: true };
  const scope = {
    location: new URL(scriptUrl),
    caches: caches as unknown as CacheStorage,
    crypto: globalThis.crypto,
    async fetch(req: Request) {
      state.requests.push(req);
      if (!state.online) throw new TypeError("Failed to fetch");
      const body = files(req.url);
      return body === null ? new Response("not found", { status: 404 }) : new Response(body);
    },
    async skipWaiting() {
      state.skipped++;
    },
    clients: {
      async claim() {
        state.claimed++;
      },
    },
    addEventListener(type: string, fn: Listener) {
      listeners.set(type, [...(listeners.get(type) ?? []), fn]);
    },
  } satisfies WorkerScope;

  async function dispatch(type: string, init: object = {}): Promise<Response | undefined> {
    const waits: Promise<unknown>[] = [];
    let response: Response | Promise<Response> | undefined;
    const e = {
      ...init,
      waitUntil: (p: Promise<unknown>) => waits.push(p),
      respondWith: (r: Response | Promise<Response>) => {
        response = r;
      },
    };
    for (const fn of listeners.get(type) ?? []) (fn as (e: unknown) => void)(e);
    await Promise.all(waits);
    return response && (await response);
  }

  return {
    scope,
    caches,
    state,
    install: () => dispatch("install"),
    activate: () => dispatch("activate"),
    message: (data: unknown) => dispatch("message", { data }),
    /** a GET (mode "navigate" for page loads); a plain object, since Node's Request refuses mode "navigate" */
    fetch: (url: string, mode: RequestMode = "cors", method = "GET") =>
      dispatch("fetch", { request: { url, mode, method, headers: new Headers() } as unknown as Request }),
  };
}
