import { createServer } from "node:http";
import type { AddressInfo } from "node:net";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import type { ReadableStream as NodeReadableStream } from "node:stream/web";
import { createProxy, type Proxy, type ProxyOptions } from "./proxy.ts";

export interface ServeOptions extends ProxyOptions {
  port?: number;
  host?: string;
}

export interface RunningProxy {
  url: string;
  port: number;
  proxy: Proxy;
  close(): Promise<void>;
}

export async function serveProxy(options: ServeOptions = {}): Promise<RunningProxy> {
  const { port = 8787, host = "127.0.0.1", ...rest } = options;
  if (!host.trim()) throw new Error("invalid --host");
  const proxy = createProxy(rest);
  const server = createServer(async (req, res) => {
    const abort = new AbortController();
    res.on("close", () => { if (!res.writableFinished) abort.abort(); });
    try {
      const remoteAddress = req.socket.remoteAddress;
      if (!remoteAddress) throw new Error("missing client IP address");
      const url = new URL(req.url ?? "/", "http://proxy.local");
      const body = req.method === "GET" || req.method === "HEAD" ? undefined : (Readable.toWeb(req) as ReadableStream);
      const headers = new Headers();
      for (const [k, v] of Object.entries(req.headers)) if (v !== undefined) headers.set(k, Array.isArray(v) ? v.join(", ") : v);
      const response = await proxy.handle(new Request(url, {
        method: req.method, headers, signal: abort.signal, ...(body ? { body, duplex: "half" } : {}),
      } as RequestInit), remoteAddress);
      if (response.status === 413 && !req.complete) res.setHeader("connection", "close");
      res.writeHead(response.status, Object.fromEntries(response.headers));
      if (req.method === "HEAD" || !response.body) res.end();
      else await pipeline(Readable.fromWeb(response.body as NodeReadableStream<Uint8Array<ArrayBuffer>>), res, { signal: abort.signal });
    } catch (error) {
      if (res.headersSent) {
        if (!abort.signal.aborted)
          (options.log ?? ((line: string) => process.stderr.write(`${line}\n`)))(`response stream failed: ${error instanceof Error ? error.message : error}`);
        res.destroy();
      } else {
        res.writeHead(400, { "content-type": "application/json", "cache-control": "no-store" });
        res.end(JSON.stringify({ error: "bad request" }));
      }
    }
  });
  try {
    await new Promise<void>((resolve, reject) => {
      server.once("error", reject);
      server.listen(port, host, () => resolve());
    });
  } catch (error) {
    await proxy.close();
    throw error;
  }
  const address = server.address() as AddressInfo;
  const shown = address.family === "IPv6" ? `[${address.address}]` : address.address;
  const prefix = (options.prefix ?? "").replace(/\/+$/, "");
  let closing: Promise<void> | undefined;
  return {
    url: `http://${shown}:${address.port}${prefix}`, port: address.port, proxy,
    close() {
      return closing ??= (async () => {
        const stopped = new Promise<void>((resolve, reject) => server.close((error) => error ? reject(error) : resolve()));
        // aborts upstream requests before connections go, so no client (one that stops reading included) delays exit
        const proxyClosed = proxy.close();
        server.closeAllConnections();
        await proxyClosed;
        await stopped;
      })();
    },
  };
}
