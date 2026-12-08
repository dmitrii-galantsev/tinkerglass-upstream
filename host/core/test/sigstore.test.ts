import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { decodeStatement, verifyAttestation } from "../src/sigstore.ts";

const set = JSON.parse(readFileSync(new URL("./fixtures/attestation-set.json", import.meta.url), "utf8"));
const [bundle] = set.bundles;

test("a GitHub build provenance bundle verifies against the public-good trust root", async () => {
  const verdict = await verifyAttestation(bundle, set.sha256);
  assert.equal(verdict.error, undefined);
  assert.equal(verdict.verified, true);
  assert.equal(verdict.identity?.issuer, "https://token.actions.githubusercontent.com");
  assert.equal(verdict.identity?.repository, "https://github.com/stv0g/tinkerglass-mod-doom");
  assert.equal(verdict.logIndex, 4289353159);
  assert.equal(verdict.signedAt?.toISOString(), "2026-12-08T00:01:26.000Z");
  assert.equal(decodeStatement(bundle).predicateType, "https://slsa.dev/provenance/v1");
});

test("tampering, a wrong digest or a foreign log fail verification", async () => {
  assert.match((await verifyAttestation(bundle, "0".repeat(64))).error ?? "", /does not cover/);
  const payload = structuredClone(bundle);
  payload.dsseEnvelope.payload = btoa(atob(bundle.dsseEnvelope.payload).replace("v0.8.1", "v0.8.2"));
  const tampered = await verifyAttestation(payload, set.sha256);
  assert.equal(tampered.verified, false);
  const foreign = structuredClone(bundle);
  foreign.verificationMaterial.tlogEntries[0].logId.keyId = btoa("x".repeat(32));
  assert.match((await verifyAttestation(foreign, set.sha256)).error ?? "", /public-good Rekor/);
  const late = structuredClone(bundle);
  late.verificationMaterial.tlogEntries[0].integratedTime = "1900000000";
  assert.equal((await verifyAttestation(late, set.sha256)).verified, false);
});
