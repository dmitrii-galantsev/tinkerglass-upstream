import { isIP, SocketAddress } from "node:net";
import { ProxyError } from "./http.ts";

const WINDOW_MS = 60_000;
const MAX_CLIENTS = 10_000;

export class RateLimitError extends ProxyError {
  readonly retryAfter: number;
  constructor(retryAfter: number, message: string) {
    super(429, `${message}; retry in ${retryAfter} seconds`);
    this.retryAfter = retryAfter;
  }
}

export function canonicalIp(address: string): string | undefined {
  if (address.includes("%")) return undefined;
  const family = isIP(address);
  if (!family) return undefined;
  const ip = new SocketAddress({ address, family: family === 4 ? "ipv4" : "ipv6" }).address;
  return ip.startsWith("::ffff:") && isIP(ip.slice(7)) === 4 ? ip.slice(7) : ip;
}

export class RateLimiter {
  private readonly clients = new Map<string, { count: number; reset: number }>();
  private readonly trusted: Set<string>;
  private readonly limit: number;
  private readonly now: () => number;
  private sweepAt = 0;

  constructor(limit: number, trustedProxies: string[], now: () => number) {
    this.limit = limit;
    this.now = now;
    this.trusted = new Set(trustedProxies);
  }

  forRequest(request: Request, remoteAddress: string): () => void {
    const peer = canonicalIp(remoteAddress);
    if (!peer) throw new ProxyError(400, "invalid client IP address");
    let client = peer;
    if (this.trusted.has(peer)) {
      const forwarded = request.headers.get("cf-connecting-ip");
      if (forwarded !== null) {
        const address = canonicalIp(forwarded);
        if (!address) throw new ProxyError(400, "invalid CF-Connecting-IP header");
        client = address;
      }
    }
    let charged = false;
    return () => {
      if (charged) return;
      const at = this.now();
      if (at >= this.sweepAt) {
        for (const [ip, window] of this.clients) if (at >= window.reset) this.clients.delete(ip);
        this.sweepAt = at + WINDOW_MS;
      }
      let window = this.clients.get(client);
      if (window && at >= window.reset) { this.clients.delete(client); window = undefined; }
      if (!window) {
        if (this.clients.size >= MAX_CLIENTS) throw new RateLimitError(60, "rate limiter client capacity reached");
        window = { count: 0, reset: at + WINDOW_MS };
        this.clients.set(client, window);
      }
      if (window.count >= this.limit)
        throw new RateLimitError(Math.max(1, Math.ceil((window.reset - at) / 1000)),
          `rate limit exceeded: ${this.limit} upstream requests per minute per IP`);
      window.count++;
      charged = true;
    };
  }
}
