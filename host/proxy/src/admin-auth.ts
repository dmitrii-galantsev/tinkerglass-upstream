import { createPrivateKey, createPublicKey, sign, verify, type KeyObject } from "node:crypto";

export const ADMIN_TOKEN_ISSUER = "tinkerglass-mod-proxy";
export const ADMIN_TOKEN_AUDIENCE = "tinkerglass-mod-proxy";
export const ATTESTATIONS_WRITE_SCOPE = "attestations:write";
export const CACHE_DELETE_SCOPE = "cache:delete";
export const YANKS_WRITE_SCOPE = "yanks:write";
export const ADMIN_TOKEN_SCOPES = [ATTESTATIONS_WRITE_SCOPE, CACHE_DELETE_SCOPE, YANKS_WRITE_SCOPE] as const;
export type AdminTokenScope = (typeof ADMIN_TOKEN_SCOPES)[number];
export const ADMIN_TOKEN_TTL_SECONDS = 3600;

const CLOCK_SKEW_SECONDS = 30;
const MAX_TOKEN_BYTES = 4096;
const BASE64URL = /^[A-Za-z0-9_-]+$/;

function isObject(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === "object" && !Array.isArray(value);
}

function decodeSegment(segment: string): Buffer | undefined {
  if (!BASE64URL.test(segment)) return undefined;
  const decoded = Buffer.from(segment, "base64url");
  return decoded.toString("base64url") === segment ? decoded : undefined;
}

export function readAdminPublicKey(pem: string): KeyObject {
  if (!pem.includes("-----BEGIN PUBLIC KEY-----")) throw new Error("admin key must be a public key PEM");
  let key: KeyObject;
  try { key = createPublicKey(pem); }
  catch (error) { throw new Error("invalid admin Ed25519 public key PEM", { cause: error }); }
  if (key.asymmetricKeyType !== "ed25519") throw new Error("admin public key must use Ed25519");
  return key;
}

export function createAdminToken(
  privateKeyPem: string,
  now = Date.now(),
  lifetimeSeconds = ADMIN_TOKEN_TTL_SECONDS,
  scopes: readonly AdminTokenScope[] = [ATTESTATIONS_WRITE_SCOPE],
): string {
  if (!Number.isSafeInteger(now) || now < 0) throw new Error("token clock must be a nonnegative millisecond timestamp");
  if (!Number.isSafeInteger(lifetimeSeconds) || lifetimeSeconds < 1 || lifetimeSeconds > ADMIN_TOKEN_TTL_SECONDS)
    throw new Error(`token lifetime must be an integer from 1 to ${ADMIN_TOKEN_TTL_SECONDS} seconds`);
  if (!scopes.length || scopes.some((scope) => !ADMIN_TOKEN_SCOPES.includes(scope)) ||
      new Set(scopes).size !== scopes.length)
    throw new Error("token scopes must be unique supported scopes");
  let key: KeyObject;
  try { key = createPrivateKey(privateKeyPem); }
  catch (error) { throw new Error("invalid admin Ed25519 private key PEM", { cause: error }); }
  if (key.asymmetricKeyType !== "ed25519") throw new Error("admin private key must use Ed25519");

  const issuedAt = Math.floor(now / 1000);
  const header = Buffer.from(JSON.stringify({ alg: "EdDSA", typ: "JWT" })).toString("base64url");
  const claims = Buffer.from(JSON.stringify({
    iss: ADMIN_TOKEN_ISSUER,
    aud: ADMIN_TOKEN_AUDIENCE,
    scope: scopes.join(" "),
    iat: issuedAt,
    exp: issuedAt + lifetimeSeconds,
  })).toString("base64url");
  const signingInput = `${header}.${claims}`;
  const signature = sign(null, Buffer.from(signingInput), key).toString("base64url");
  return `${signingInput}.${signature}`;
}

export function verifyAdminToken(
  token: string | undefined,
  key: KeyObject | undefined,
  now = Date.now(),
  requiredScope: AdminTokenScope = ATTESTATIONS_WRITE_SCOPE,
): boolean {
  if (!token || !key || token.length > MAX_TOKEN_BYTES || !Number.isSafeInteger(now) || now < 0) return false;
  const [encodedHeader, encodedClaims, encodedSignature, ...extra] = token.split(".");
  if (!encodedHeader || !encodedClaims || !encodedSignature || extra.length) return false;
  const headerBytes = decodeSegment(encodedHeader);
  const claimsBytes = decodeSegment(encodedClaims);
  const signature = decodeSegment(encodedSignature);
  if (!headerBytes || !claimsBytes || !signature) return false;

  let header: unknown;
  let claims: unknown;
  try {
    header = JSON.parse(headerBytes.toString("utf8"));
    claims = JSON.parse(claimsBytes.toString("utf8"));
  } catch { return false; }
  const scopes = isObject(claims) && typeof claims.scope === "string" ? claims.scope.split(" ") : [];
  if (!isObject(header) || header.alg !== "EdDSA" || header.typ !== "JWT" ||
      !isObject(claims) || claims.iss !== ADMIN_TOKEN_ISSUER || claims.aud !== ADMIN_TOKEN_AUDIENCE ||
      !scopes.length || scopes.some((scope) => !ADMIN_TOKEN_SCOPES.some((known) => known === scope)) ||
      new Set(scopes).size !== scopes.length || !scopes.includes(requiredScope) ||
      !Number.isSafeInteger(claims.iat) || !Number.isSafeInteger(claims.exp))
    return false;

  const issuedAt = claims.iat as number;
  const expiresAt = claims.exp as number;
  const nowSeconds = Math.floor(now / 1000);
  if (issuedAt < 0 || issuedAt > nowSeconds + CLOCK_SKEW_SECONDS || expiresAt <= nowSeconds ||
      expiresAt <= issuedAt || expiresAt - issuedAt > ADMIN_TOKEN_TTL_SECONDS)
    return false;
  try { return verify(null, Buffer.from(`${encodedHeader}.${encodedClaims}`), key, signature); }
  catch { return false; }
}
