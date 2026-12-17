#!/usr/bin/env node
import { writeFileSync } from 'node:fs';

const OUT = process.argv[2] || new URL('./trace.json', import.meta.url).pathname;
const SEED = +(process.argv[3] || 5);
const DT = 0.05;
const DUR = 60;
const DEG = Math.PI / 180;

function mulberry32(a) {
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
const rng = mulberry32(SEED);
const ph = Array.from({ length: 12 }, () => rng() * 6.283);

const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
const lerp = (a, b, t) => a + (b - a) * t;
const smooth = (a, b, x) => { const t = clamp((x - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); };
const wrap180 = (a) => ((((a + 180) % 360) + 360) % 360) - 180;
const wrap360 = (a) => ((a % 360) + 360) % 360;
const r1 = (x) => Math.round(x * 10) / 10;
const r2 = (x) => Math.round(x * 100) / 100;

const TARGET = { az: 75, el: 4 };
const ANT_AZ = [-45, 45, 135, -135];
const RANGE = [-100, -30];
const CLIP_DB = -38;
const FLOOR = -95;

function keyed(keys, t) {
  if (t <= keys[0][0]) return keys[0][1];
  for (let i = 1; i < keys.length; i++) {
    if (t <= keys[i][0]) {
      const [t0, v0] = keys[i - 1], [t1, v1] = keys[i];
      return lerp(v0, v1, smooth(t0, t1, t));
    }
  }
  return keys[keys.length - 1][1];
}

function yawAt(t) {
  let y;
  if (t < 14) y = keyed([[0, 0], [4, -8], [8, 6], [14, 40]], t);
  else if (t < 26) y = 40 + 30 * (t - 14);
  else y = keyed([[26, 400], [32, 435], [36, 435], [38, 265], [40.5, 435], [60, 435]], t);
  const scan = t > 26 ? (t > 41 && t < 47 ? 14 : 5) : 0;
  return y + scan * Math.sin(0.35 * 6.283 * t + ph[0]) * (t > 26 && t < 36 ? 1 : t > 40.5 ? 1 : 0);
}
const pitchAt = (t) => keyed([[0, 0], [18, 0], [20, 22], [22, 22], [24, -15], [26, 0], [60, 0]], t) + 1.5 * Math.sin(1.3 * t + ph[1]);
const rollAt = (t) => keyed([[0, 0], [27.5, 0], [28.5, 30], [31, 30], [32.5, 0], [60, 0]], t) + 2.5 * Math.sin(0.9 * t + ph[2]);

const distAt = (t) => (t < 30 ? 120 : Math.max(3, 120 - 4 * (t - 30)));

const dirFromAzEl = (az, el) => [Math.cos(el * DEG) * Math.cos(az * DEG), Math.cos(el * DEG) * Math.sin(az * DEG), -Math.sin(el * DEG)];
function toHead(yaw, pitch, roll, v) {
  const cy = Math.cos(yaw * DEG), sy = Math.sin(yaw * DEG), cp = Math.cos(pitch * DEG), sp = Math.sin(pitch * DEG), cr = Math.cos(roll * DEG), sr = Math.sin(roll * DEG);
  const R = [
    [cy * cp, cy * sp * sr - sy * cr, cy * sp * cr + sy * sr],
    [sy * cp, sy * sp * sr + cy * cr, sy * sp * cr - cy * sr],
    [-sp, cp * sr, cp * cr],
  ];
  return [R[0][0] * v[0] + R[1][0] * v[1] + R[2][0] * v[2], R[0][1] * v[0] + R[1][1] * v[1] + R[2][1] * v[2], R[0][2] * v[0] + R[1][2] * v[1] + R[2][2] * v[2]];
}
function pattern(h) {
  return ANT_AZ.map((a) => {
    const b = dirFromAzEl(a, 0);
    const c = clamp(b[0] * h[0] + b[1] * h[1] + b[2] * h[2], -1, 1);
    return 10 * Math.log10(0.05 + 0.95 * Math.pow((1 + c) / 2, 3)) - 9 * (1 - smooth(-0.4, 0.5, h[0]));
  });
}

const u = dirFromAzEl(TARGET.az, TARGET.el);
const frames = [];
const ringMem = new Array(72).fill(null);
let peakDb = FLOOR;
let info = 0;
let prevYaw = yawAt(0);
let behind = false;
let lostFor = 0;
let lastFix = { az: TARGET.az + 20, el: 0, sigma: 90, conf: 0 };
let wasLost = false;
let hadFix = false;
const dHist = [];

const events = [
  { t: 0, label: 'SEARCH' },
  { t: 2.7, label: 'NOCAL: signal, no calibration' },
  { t: 8, label: 'calibration loaded, TURN' },
  { t: 14, label: 'full turn' },
  { t: 26, label: 'face the target, head tilt' },
  { t: 30, label: 'walk toward it' },
  { t: 34, label: 'STALE' },
  { t: 36, label: 'glance back, BEHIND' },
  { t: 41, label: 'signal blocked, LOST from 43' },
  { t: 47, label: 'signal back' },
  { t: 57.5, label: 'NEAR' },
];

for (let i = 0; i * DT <= DUR + 1e-9; i++) {
  const t = i * DT;
  const yaw = yawAt(t), pitch = pitchAt(t), roll = rollAt(t);
  const d = distAt(t);
  const appear = smooth(2.2, 3.4, t);
  const att = 55 * smooth(41, 41.6, t) * (1 - smooth(46.4, 47, t));
  const base = -20 - 20 * Math.log10(d) - (1 - appear) * 40 - att;
  const h = toHead(yaw, pitch, roll, u);
  const g = pattern(h);
  const ant = g.map((x, k) => Math.max(FLOOR - 2 + 1.2 * Math.sin(5 * t + k), base + x + 1.3 * Math.sin(1.3 * t + k * 1.7 + ph[3]) + 0.7 * Math.sin(3.1 * t + k * 2.3)));
  const level = Math.max(...ant);
  peakDb = Math.max(level, peakDb - 0.6 * DT);
  const gain = -clamp(level + 75, 0, 30);
  const clip = ant.map((x) => x > CLIP_DB);
  const signal = level > FLOOR + 5;

  info += Math.abs(wrap180(yaw - prevYaw)) * (signal && t >= 8 ? 1 : 0);
  prevYaw = yaw;
  if (!signal && t > 40) lostFor += DT; else lostFor = 0;

  const bin = Math.round(wrap360(yaw) / 5) % 72;
  const hy = toHead(yaw, 0, 0, u);
  ringMem[bin] = signal ? Math.max(...pattern(hy)) + base : null;

  let fixState;
  if (t < 8) fixState = signal ? 'NOCAL' : 'SEARCH';
  else if (lostFor >= 2) fixState = 'LOST';
  else if (!hadFix && info < 90) fixState = 'TURN';
  else { fixState = 'FIX'; hadFix = true; }
  if (fixState === 'LOST') wasLost = true;
  else if (wasLost && signal) {
    info = Math.min(info, 70);
    wasLost = false;
  }

  let sigma = 8 + 70 * Math.exp(-info / 130);
  let conf = clamp(105 - sigma * 1.7, 0, 100);
  if (fixState === 'FIX' && t >= 34 && t < 39) { fixState = 'STALE'; conf *= 0.62; sigma *= 1.5; }
  if (fixState === 'TURN') { sigma = Math.max(sigma, 45); conf = Math.min(conf, 12); }
  if (fixState === 'NOCAL' || fixState === 'SEARCH') { sigma = 90; conf = 0; }
  const nearNow = signal && gain <= -29 && clip.some(Boolean);

  let az, el;
  if (fixState === 'LOST' || (lostFor > 0 && fixState !== 'NOCAL')) {
    az = lastFix.az; el = lastFix.el; sigma = lastFix.sigma; conf = lastFix.conf * (fixState === 'LOST' ? 0.5 : 1);
  } else {
    const e = 0.55 * Math.sin(0.7 * t + ph[4]) + 0.35 * Math.sin(1.9 * t + ph[5]);
    const e2 = 0.5 * Math.sin(0.9 * t + ph[6]) + 0.3 * Math.sin(2.3 * t + ph[7]);
    az = wrap360(TARGET.az + sigma * 0.7 * e);
    el = TARGET.el + sigma * 0.3 * e2;
    if (fixState === 'NOCAL' || fixState === 'SEARCH') { az = wrap360(TARGET.az + 25 * Math.sin(0.4 * t + ph[8])); el = 0; }
    lastFix = { az, el, sigma, conf };
  }
  if (fixState === 'FIX' && nearNow) fixState = 'NEAR';
  if (fixState === 'FIX' || fixState === 'STALE') {
    const rel = wrap180(az - yaw);
    behind = behind ? Math.abs(rel) > 80 : Math.abs(rel) > 90;
    if (behind && fixState === 'FIX') fixState = 'BEHIND';
  } else behind = false;

  const sx = 0.18 + 0.5 * Math.exp(-info / 200);
  const f = fixState === 'NOCAL' || fixState === 'SEARCH' || fixState === 'TURN' ? 99 : Math.pow(10, sx);
  const bias = Math.pow(10, sx * 0.6 * Math.sin(0.5 * t + ph[9]));
  dHist.push(d);
  const d3 = dHist[Math.max(0, dHist.length - 1 - Math.round(3 / DT))];
  const slope = d3 > 0 ? 20 * Math.log10(d3 / d) / 3 : 0;
  const trend = fixState === 'LOST' || !signal ? 0 : slope > 1.5 ? -2 : slope > 0.5 ? -1 : slope < -1.5 ? 2 : slope < -0.5 ? 1 : 0;
  const mEst = d * bias;
  const band = fixState === 'NEAR' ? 'vnear' : mEst < 12 ? 'vnear' : mEst < 30 ? 'near' : mEst < 300 ? 'mid' : 'far';

  const fr = {
    t: r2(t),
    head: { yaw: r1(wrap180(yaw)), pitch: r1(pitch), roll: r1(roll) },
    fix: {
      az: r1(az), el: r1(el), sigma_deg: r1(sigma), conf: r1(conf), state: fixState,
      ambiguous: fixState === 'FIX' && info > 90 && info < 220 && t < 24,
    },
    dist: { m: r1(mEst), f: r2(f), trend, band },
    ant: ant.map(r1),
    clip: clip,
    suspect: [false, false, t >= 34 && t < 39, false],
    gain_db: r1(gain),
    level_db: r1(level),
    peak_db: r1(peakDb),
    truth: { az: TARGET.az, el: TARGET.el, dist_m: r1(d) },
  };
  if (i % 4 === 0) fr.ring = ringMem.map((v) => (v === null ? null : r1(v)));
  frames.push(fr);
}

const meta = {
  generator: 'gen-trace.mjs',
  seed: SEED,
  rate_hz: 1 / DT,
  freq_mhz: 5806,
  bw_mhz: 10,
  signal: 'steady',
  range_db: RANGE,
  clip_db: CLIP_DB,
  ant_az: ANT_AZ,
  fix_frame: 'world',
  units: 'm',
  note: 'synthetic; distance walk is time compressed',
  events,
};
writeFileSync(OUT, JSON.stringify({ meta, frames }));
const counts = {};
for (const fr of frames) counts[fr.fix.state] = (counts[fr.fix.state] || 0) + 1;
console.log(OUT, frames.length + ' frames', JSON.stringify(counts));
