// A three-way merge of a mod.json by its structure, for `tg dev stack merge`: both sides adding entries to one array
// (assets, capabilities) is not a conflict, and the file keeps the way our side wrote it (inline arrays, one-line objects).
type Json = unknown;
const isObj = (v: Json): v is Record<string, Json> => typeof v === "object" && v !== null && !Array.isArray(v);
const same = (a: Json, b: Json) => JSON.stringify(a) === JSON.stringify(b);
const brief = (v: Json) => { const s = JSON.stringify(v) ?? "nothing"; return s.length > 40 ? `${s.slice(0, 37)}...` : s; };

class Unresolvable extends Error {}

function merge3(path: string, base: Json, ours: Json, theirs: Json, version: string | undefined, notes: string[]): Json {
  if (same(ours, theirs)) return ours;
  if (same(base, ours)) return theirs;
  if (same(base, theirs)) return ours;
  if (isObj(ours) && isObj(theirs)) {
    const b = isObj(base) ? base : {}, out: Record<string, Json> = {};
    for (const k of [...Object.keys(ours), ...Object.keys(theirs).filter((x) => !(x in ours))]) {
      const v = merge3(path ? `${path}.${k}` : k, b[k], ours[k], theirs[k], version, notes);
      if (v !== undefined) out[k] = v;
    }
    return out;
  }
  if (Array.isArray(ours) && Array.isArray(theirs)) {
    const b = Array.isArray(base) ? base : [], has = (list: Json[], x: Json) => list.some((y) => same(x, y));
    const out = ours.filter((x) => !(has(b, x) && !has(theirs, x)));
    const added: Json[] = [], removed = ours.filter((x) => has(b, x) && !has(theirs, x));
    theirs.forEach((x) => {
      if (has(out, x) || has(b, x)) return;
      out.push(x);
      added.push(x);
    });
    if (added.length) notes.push(`${path}: both sides' entries kept (added ${added.map(brief).join(", ")} from theirs)`);
    if (removed.length) notes.push(`${path}: removed ${removed.map(brief).join(", ")} as theirs did`);
    return out;
  }
  if (path === "version") {
    if (!version) throw new Unresolvable("version");
    notes.push(`version: ${version}`);
    return version;
  }
  notes.push(`${path}: kept ours (${brief(ours)}), theirs has ${brief(theirs)}`);
  return ours;
}

// ---- the text of our side, patched where the merge differs from it ----

const WS = /\s/;
const skipWs = (t: string, i: number) => { while (WS.test(t[i] ?? "x")) i++; return i; };
const skipString = (t: string, i: number) => { for (i++; t[i] !== '"'; i += t[i] === "\\" ? 2 : 1); return i + 1; };
function skipValue(t: string, i: number): number {
  if (t[i] === '"') return skipString(t, i);
  if (t[i] === "{" || t[i] === "[") {
    for (let depth = 0; ; i++) {
      if (t[i] === '"') { i = skipString(t, i) - 1; continue; }
      if (t[i] === "{" || t[i] === "[") depth++;
      else if ((t[i] === "}" || t[i] === "]") && --depth === 0) return i + 1;
    }
  }
  while (!/[,}\]\s]/.test(t[i] ?? ",")) i++;
  return i;
}
interface Span { key: string; from: number; to: number; at: number }
function members(t: string, open: number): Span[] {
  const out: Span[] = [];
  let i = skipWs(t, open + 1);
  while (t[i] !== "}") {
    const end = skipString(t, i), key = JSON.parse(t.slice(i, end)) as string, at = i;
    i = skipWs(t, skipWs(t, end) + 1);
    const to = skipValue(t, i);
    out.push({ key, from: i, to, at });
    i = skipWs(t, to);
    if (t[i] === ",") i = skipWs(t, i + 1);
  }
  return out;
}

const inline = (v: Json): string => Array.isArray(v) ? `[${v.map(inline).join(", ")}]`
  : isObj(v) ? (Object.keys(v).length ? `{ ${Object.entries(v).map(([k, x]) => `${JSON.stringify(k)}: ${inline(x)}`).join(", ")} }` : "{}") : JSON.stringify(v);
const depth = (v: Json): number => Array.isArray(v) || isObj(v) ? 1 + Math.max(0, ...Object.values(v).map(depth)) : 0;
const flat = (v: Json) => depth(v) === 0 || (depth(v) <= 2 && inline(v).length <= 100);
const pretty = (v: Json, ind: string): string => flat(v) ? inline(v) : Array.isArray(v)
  ? `[\n${v.map((x) => `${ind}  ${pretty(x, `${ind}  `)}`).join(",\n")}\n${ind}]`
  : `{\n${Object.entries(v as object).map(([k, x]) => `${ind}  ${JSON.stringify(k)}: ${pretty(x, `${ind}  `)}`).join(",\n")}\n${ind}}`;

/** Edits that turn `text` (of `ours`) into `merged`: changed members are replaced in the style they had, new ones follow the member before them. */
function patch(text: string, open: number, ours: Record<string, Json>, merged: Record<string, Json>, edits: { from: number; to: number; text: string }[]): boolean {
  const spans = members(text, open);
  if (Object.keys(ours).some((k) => !(k in merged))) return false;
  const lineIndent = (at: number) => text.slice(text.lastIndexOf("\n", at) + 1, at).replace(/\S.*$/, "");
  const multi = text.slice(open, spans.at(-1)?.to ?? open).includes("\n");
  let last: Span | undefined;
  for (const k of Object.keys(merged)) {
    const s = spans.find((x) => x.key === k);
    if (!s) {
      if (!multi) return false;
      const ind = lineIndent(spans[0].at), after = last ?? spans.at(-1)!;
      edits.push({ from: after.to, to: after.to, text: `,\n${ind}${JSON.stringify(k)}: ${pretty(merged[k], ind)}` });
      continue;
    }
    last = s;
    if (same(ours[k], merged[k])) continue;
    const old = text.slice(s.from, s.to);
    if (isObj(ours[k]) && isObj(merged[k]) && old.includes("\n")) { if (!patch(text, s.from, ours[k], merged[k], edits)) return false; continue; }
    edits.push({ from: s.from, to: s.to, text: old.includes("\n") ? pretty(merged[k], lineIndent(s.at)) : inline(merged[k]) });
  }
  return true;
}

/** Merge three texts of a mod.json. Null when a conflict has no structural answer (the version, with none given) or a side is not JSON. */
export function mergeManifest(base: string | null, ours: string, theirs: string, version?: string): { text: string; notes: string[] } | null {
  let o: Json, t: Json;
  try { o = JSON.parse(ours); t = JSON.parse(theirs); } catch { return null; }
  if (!isObj(o) || !isObj(t)) return null;
  let b: Json;
  try { b = base === null ? {} : JSON.parse(base); } catch { return null; }
  const notes: string[] = [];
  let merged: Json;
  try { merged = merge3("", b, o, t, version, notes); } catch (e) { if (e instanceof Unresolvable) return null; throw e; }
  const edits: { from: number; to: number; text: string }[] = [];
  const fits = patch(ours, ours.indexOf("{"), o, merged as Record<string, Json>, edits);
  let text = ours;
  if (fits) for (const e of edits.sort((x, y) => y.from - x.from)) text = text.slice(0, e.from) + e.text + text.slice(e.to);
  if (!fits || !same(JSON.parse(text), merged)) text = `${JSON.stringify(merged, null, 2)}\n`;
  return { text, notes };
}
