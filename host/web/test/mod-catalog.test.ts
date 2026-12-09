import assert from "node:assert/strict";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import type { Component } from "svelte";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { compile } from "svelte/compiler";
import { render } from "svelte/server";

test("mod catalog displays manifest validation errors", async () => {
  const dir = dirname(fileURLToPath(import.meta.url));
  const source = join(dir, "../src/lib/components/ModCatalog.svelte");
  const tmp = mkdtempSync(join(dir, ".catalog-test-"));
  try {
    const compiled = join(tmp, "catalog.js");
    writeFileSync(compiled, compile(readFileSync(source, "utf8"), { filename: source, generate: "server" }).js.code);
    const { default: Catalog } = (await import(pathToFileURL(compiled).href)) as {
      default: Component<{ found: Record<string, unknown> }>;
    };
    const manifest = {
      schema: 3,
      id: "example",
      name: "Example",
      version: "1.0.0",
      summary: "test",
      sdk: "*",
      platforms: { zv902: "*" },
      build: { preload: { src: ["main.c"] } },
    };
    const valid = render(Catalog, { props: { found: { "mods/example/mod.json": manifest } } }).body;
    assert.match(valid, /Example/);
    const invalid = render(Catalog, {
      props: {
        found: {
          "mods/example/mod.json": { ...manifest, build: { preload: { src: 42 } } },
        },
      },
    }).body;
    assert.match(invalid, /role="alert"/);
    assert.match(invalid, /mods\/example\/mod\.json.*\/build\/preload\/src.*must be array/);
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }
});
