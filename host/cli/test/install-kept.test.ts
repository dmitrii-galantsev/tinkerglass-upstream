// An installed mod that this tinkerglass cannot load stops `tg install`: the error names it and the way on.
import assert from "node:assert/strict";
import { test } from "node:test";
import { IncompatibleModError } from "../../core/src/mod/release.ts";
import { keepInstalled } from "../src/commands.ts";

test("an installed mod built with a newer SDK is named with the option that leaves it out; other errors stay as they are", async () => {
  const sdk = new IncompatibleModError("release.json: qol 0.4.0 was built with SDK 1.99.0"), lost = new Error("installed file hash mismatch");
  await assert.rejects(keepInstalled("qol", Promise.reject(sdk)), /qol 0\.4\.0 was built with SDK 1\.99\.0; --remove=qol installs without it$/);
  await assert.rejects(keepInstalled("qol", Promise.reject(lost)), (e) => e === lost);
  assert.equal(await keepInstalled("qol", Promise.resolve(1)), 1);
});
