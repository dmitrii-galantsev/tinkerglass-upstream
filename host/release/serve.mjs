// Runs the tinkerglass web app from this release zip's folder: `node serve.mjs [port]`.
// Needs only Node.js (any current version) and Chrome, Edge, Brave or Opera. Serves ./site on
// http://localhost:<port>/app/ (default 5199; keep the port, the browser's USB permission is per address).
import { createServer } from "node:http";
import { existsSync, readFileSync, statSync } from "node:fs";
import { extname, join, normalize, sep } from "node:path";
import { fileURLToPath } from "node:url";

const root = normalize(join(fileURLToPath(new URL(".", import.meta.url)), "site") + sep);
const port = Number(process.argv[2] ?? 5199);
const TYPES = {
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript",
  ".css": "text/css",
  ".json": "application/json",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".zip": "application/zip",
  ".wasm": "application/wasm",
  ".webmanifest": "application/manifest+json",
};
if (!existsSync(root)) {
  console.error("no site folder next to serve.mjs: unzip the whole release first");
  process.exit(1);
}

createServer((req, res) => {
  let p;
  try {
    p = normalize(join(root, decodeURIComponent((req.url ?? "/").split("?")[0])));
  } catch {
    res.writeHead(400).end();
    return;
  }
  if (!p.startsWith(root.slice(0, -1))) {
    res.writeHead(403).end();
    return;
  }
  if (existsSync(p) && statSync(p).isDirectory()) p = join(p, "index.html");
  if (!existsSync(p) && existsSync(`${p}.html`)) p = `${p}.html`;
  if (!existsSync(p)) {
    res.writeHead(404).end("not found");
    return;
  }
  res.writeHead(200, { "content-type": TYPES[extname(p)] ?? "application/octet-stream" });
  res.end(readFileSync(p));
})
  .on("error", (e) => {
    console.error(e.code === "EADDRINUSE" ? `port ${port} is in use: node serve.mjs <other port>` : String(e));
    process.exit(1);
  })
  .listen(port, "127.0.0.1", () => console.log(`tinkerglass: http://localhost:${port}/app/  (Ctrl+C to stop)`));
