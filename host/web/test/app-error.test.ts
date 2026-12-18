import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { registerHooks } from "node:module";
import { test } from "node:test";
import { compileModule } from "svelte/compiler";
import ts from "typescript";

test("direct error assignments clear the previous guard label", async (t) => {
  const appUrl = new URL("../src/lib/app.svelte.ts", import.meta.url);
  const linkUrl = new URL("../../core/src/link.ts", import.meta.url);
  const moduleUrl = (source: string) => ({ url: `data:text/javascript,${encodeURIComponent(source)}`, shortCircuit: true });
  const hook = registerHooks({
    resolve(specifier, context, next) {
      if (context.parentURL === appUrl.href) {
        if (specifier === "$app/paths") return moduleUrl("export const asset = (p) => p;");
        if (specifier === "./site.ts") return moduleUrl('export const SOURCE = "official", BUNDLE_PATH = "", BUNDLE_SHA256 = null, PREVIEW_PR = undefined;');
        if (specifier === "./update.svelte.ts") return moduleUrl('export const BUSY_LOCK = "test";');
        if (specifier === "./connection.svelte.ts") return moduleUrl("export const connection = {};");
        if (specifier === "#core/link.ts") return moduleUrl(`export * from ${JSON.stringify(linkUrl.href)};
          export const connectControl = (usb) => usb.fixtureLink;`);
      }
      return next(specifier, context);
    },
    load(url, context, next) {
      if (url.startsWith("file:") && /\.c?js$/.test(url) && (context.format ?? "commonjs") === "commonjs")
        return { format: "commonjs", source: readFileSync(new URL(url)), shortCircuit: true };
      if (url !== appUrl.href) return next(url, context);
      const plain = ts.transpileModule(readFileSync(appUrl, "utf8"), {
        compilerOptions: { target: ts.ScriptTarget.ESNext, module: ts.ModuleKind.ESNext },
      }).outputText;
      return { source: compileModule(plain, { generate: "client" }).js.code, format: "module", shortCircuit: true };
    },
  });
  t.after(() => hook.deregister());
  const { app } = await import("../src/lib/app.svelte.ts");
  const previous = app.error;
  const previousFrom = app.errorFrom;
  try {
    app.error = "save failed";
    app.errorFrom = "Saving";
    assert.equal(app.errorFrom, "Saving");
    app.error = "direct failure";
    assert.equal(app.error, "direct failure");
    assert.equal(app.errorFrom, null);
    app.errorFrom = "Saving";
    app.error = null;
    assert.equal(app.errorFrom, null);
  } finally {
    app.error = previous;
    app.errorFrom = previousFrom;
  }
});
