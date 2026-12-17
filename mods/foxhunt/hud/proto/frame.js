import { DEG, clamp, dirFromAzEl, azElFromDir, rotFromEuler, mulRV, mulRtV, wrap180, wrap360 } from './math3.js';

export const STATES = ['SEARCH', 'TURN', 'FIX', 'BEHIND', 'NEAR', 'LOST', 'NOCAL', 'STALE'];
export const NB = 72;
export const NR = 24;

export const DEFAULT_META = {
  freq_mhz: 5806,
  bw_mhz: 10,
  signal: 'steady',
  duty: 1,
  range_db: [-100, -30],
  ant_az: [-45, 45, 135, -135],
  fix_frame: 'world',
};

export function normalizeMeta(m = {}) {
  const o = { ...DEFAULT_META, ...m };
  if (!Array.isArray(o.range_db) || o.range_db.length < 2) o.range_db = DEFAULT_META.range_db;
  return o;
}

const num = (x, d) => (typeof x === 'number' && Number.isFinite(x) ? x : d);
const arr4 = (a, d) => (Array.isArray(a) ? [0, 1, 2, 3].map((i) => (a[i] === undefined ? d : a[i])) : [d, d, d, d]);

export function normalizeFrame(raw, meta) {
  const head = { yaw: num(raw.head?.yaw, 0), pitch: num(raw.head?.pitch, 0), roll: num(raw.head?.roll, 0) };
  const R = rotFromEuler(head.yaw, head.pitch, head.roll);
  const rf = raw.fix || {};
  let az = num(rf.az, 0);
  let el = num(rf.el, 0);
  let u = dirFromAzEl(az, el);
  if (meta.fix_frame === 'head') {
    u = mulRV(R, u);
    [az, el] = azElFromDir(u);
  }
  let alt = null;
  if (rf.ambiguous) {
    if (rf.alt && typeof rf.alt.az === 'number') alt = dirFromAzEl(rf.alt.az, num(rf.alt.el, el));
    else alt = dirFromAzEl(az + 180, el);
  }
  const state = STATES.includes(rf.state) ? rf.state : 'SEARCH';
  const fix = {
    u,
    az: wrap360(az),
    el,
    sigma: num(rf.sigma_deg, 90),
    conf: clamp(num(rf.conf, 0), 0, 100),
    state,
    ambiguous: !!rf.ambiguous,
    alt,
    lost_s: typeof rf.lost_s === 'number' ? rf.lost_s : null,
  };
  const rd = raw.dist || {};
  const dist = {
    m: typeof rd.m === 'number' && rd.m > 0 ? rd.m : null,
    f: num(rd.f, 99),
    trend: clamp(Math.round(num(rd.trend, 0)), -2, 2),
    band: ['vnear', 'near', 'mid', 'far'].includes(rd.band) ? rd.band : 'far',
  };
  const lo = meta.range_db[0];
  let ring = null;
  if (Array.isArray(raw.ring) && raw.ring.length === NB) ring = raw.ring.map((v) => (typeof v === 'number' ? v : NaN));
  let heat = null;
  if (Array.isArray(raw.heat) && raw.heat.length === NB) {
    heat = new Float32Array(NB * NR);
    for (let b = 0; b < NB; b++) for (let j = 0; j < NR; j++) heat[b * NR + j] = clamp(num(raw.heat[b]?.[j], 0), 0, 1);
  }
  const t = raw.truth;
  return {
    t: num(raw.t, 0),
    head,
    R,
    fix,
    dist,
    ant: arr4(raw.ant, lo),
    clip: arr4(raw.clip, false).map(Boolean),
    suspect: arr4(raw.suspect, false).map(Boolean),
    gain: num(raw.gain_db, 0),
    level: num(raw.level_db, lo),
    peak: num(raw.peak_db, num(raw.level_db, lo)),
    ring,
    heat,
    truth: t ? { az: num(t.az, 0), el: num(t.el, 0), dist: num(t.dist_m, 0) } : null,
    screen: raw.screen || 'HUNT',
    cal: raw.cal || null,
    spectrum: raw.spectrum || null,
  };
}

export const angDiff = (a, b) => wrap180(a - b);

export function relAngles(R, u) {
  const h = mulRtV(R, u);
  return { h, az: Math.atan2(h[1], h[0]) / DEG, el: Math.asin(clamp(-h[2], -1, 1)) / DEG };
}

export function synthHeat(out, fix, dist, range) {
  const sig = Math.max(fix.sigma, 4);
  const lmin = Math.log10(range.dmin);
  const lmax = Math.log10(range.dmax);
  const honest = dist.m && dist.f <= 3;
  const xhat = honest ? Math.log10(dist.m) : (lmin + lmax) / 2;
  const sx = honest ? Math.max(Math.log10(dist.f), 0.06) : 0.7;
  let mx = 0;
  for (let b = 0; b < NB; b++) {
    const pa = Math.exp(-0.5 * Math.pow(angDiff(b * 5, fix.az) / sig, 2));
    for (let j = 0; j < NR; j++) {
      const x = lmin + ((j + 0.5) / NR) * (lmax - lmin);
      const v = pa * Math.exp(-0.5 * Math.pow((x - xhat) / sx, 2));
      out[b * NR + j] = v;
      if (v > mx) mx = v;
    }
  }
  if (mx > 0) for (let i = 0; i < out.length; i++) out[i] /= mx;
  return out;
}

export const RING_SPAN_DB = 14;
export function ringNorm(ringDb) {
  let mx = -1e9;
  for (const v of ringDb) if (Number.isFinite(v) && v > mx) mx = v;
  return ringDb.map((v) => (Number.isFinite(v) ? clamp(1 - (mx - v) / RING_SPAN_DB, 0, 1) : NaN));
}

export function firstHarmonic(ringVals) {
  let c = 0, s = 0, n = 0;
  for (let b = 0; b < NB; b++) {
    const v = ringVals[b];
    if (!Number.isFinite(v)) continue;
    c += v * Math.cos(b * 5 * DEG);
    s += v * Math.sin(b * 5 * DEG);
    n++;
  }
  if (n < 12 || Math.hypot(c, s) < 1e-3) return null;
  return wrap360(Math.atan2(s, c) / DEG);
}

export function raceChannel(mhz) {
  const R = [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917];
  for (let i = 0; i < 8; i++) if (Math.abs(R[i] - mhz) <= 3) return 'R' + (i + 1);
  const F = [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880];
  for (let i = 0; i < 8; i++) if (Math.abs(F[i] - mhz) <= 3) return 'F' + (i + 1);
  const A = [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725];
  for (let i = 0; i < 8; i++) if (Math.abs(A[i] - mhz) <= 3) return 'A' + (i + 1);
  const B = [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866];
  for (let i = 0; i < 8; i++) if (Math.abs(B[i] - mhz) <= 3) return 'B' + (i + 1);
  const E = [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945];
  for (let i = 0; i < 8; i++) if (Math.abs(E[i] - mhz) <= 3) return 'E' + (i + 1);
  return null;
}

function round2(m) {
  if (m < 10) return Math.max(1, Math.round(m));
  if (m < 100) return Math.round(m / 5) * 5;
  if (m < 1000) return Math.round(m / 10) * 10;
  return Math.round(m / 100) * 100;
}

export function fmtLen(m, units = 'm') {
  if (units === 'ft') {
    const ft = m * 3.28084;
    if (ft >= 2640) return { n: (ft / 5280).toFixed(1), u: 'mi' };
    return { n: String(round2(ft)), u: 'ft' };
  }
  if (m >= 1000) return { n: (m / 1000).toFixed(1), u: 'km' };
  return { n: String(round2(m)), u: 'm' };
}

export const BAND_WORD = { vnear: 'Very near', near: 'Near', mid: 'Mid', far: 'Far' };
