import { DEG, clamp, lerp, smooth, dirFromAzEl, mulRtV, rotFromEuler, wrap180, wrap360, dot, mulberry32 } from './math3.js';
import { NB, normalizeMeta } from './frame.js';

export const SCENE_KEYS = ['SEARCH', 'TURN', 'FIX', 'BEHIND', 'NEAR', 'LOST', 'NOCAL', 'STALE', 'PICK', 'CAL'];

const SCENES = {
  SEARCH: { state: 'SEARCH', signal: false, conf: 0, sigma: 90, dist: 120 },
  TURN: { state: 'TURN', signal: true, az: 70, el: 2, dist: 150, conf: 9, sigma: 60, fHide: true },
  FIX: { state: 'FIX', signal: true, az: 62, el: 4, dist: 120, conf: 72, sigma: 12, trend: -1 },
  BEHIND: { state: 'FIX', signal: true, az: 150, el: 2, dist: 80, conf: 66, sigma: 14, trend: 0 },
  NEAR: { state: 'NEAR', signal: true, az: 30, el: 0, dist: 6, conf: 85, sigma: 8, trend: -2 },
  LOST: { state: 'LOST', signal: false, az: 62, el: 4, dist: 120, conf: 30, sigma: 25 },
  NOCAL: { state: 'NOCAL', signal: true, az: 62, el: 0, dist: 150, conf: 0, sigma: 90, fHide: true, ringFrac: 0.55 },
  STALE: { state: 'STALE', signal: true, az: 62, el: 4, dist: 200, conf: 58, sigma: 18, trend: 1 },
  PICK: { screen: 'PICK', state: 'SEARCH', signal: false, conf: 0, sigma: 90, dist: 120 },
  CAL: { screen: 'CAL', state: 'NOCAL', signal: true, az: 20, el: 0, dist: 8, conf: 0, sigma: 90, fHide: true },
};

const FLOOR = -95;
const CLIP_DB = -38;

function pattern(h, antAz) {
  return antAz.map((a) => {
    const b = dirFromAzEl(a, 0);
    const c = clamp(dot(b, h), -1, 1);
    return 10 * Math.log10(0.05 + 0.95 * Math.pow((1 + c) / 2, 3)) - 9 * (1 - smooth(-0.4, 0.5, h[0]));
  });
}

export class ManualSource {
  constructor(meta) {
    this.meta = normalizeMeta(meta);
    this.head = { yaw: 0, pitch: 0, roll: 0 };
    this.P = { ...SCENES.FIX };
    this.scene = 'FIX';
    this.peakDb = FLOOR;
    this.ringMem = new Array(NB).fill(NaN);
    this.calLooks = new Float32Array(72);
    this.spin = false;
    this.spinAcc = 0;
    this.prevR = null;
    this.rate = 0;
    this.rng = mulberry32(7);
    this.setScene('FIX');
  }

  setScene(name, opts = {}) {
    this.scene = name;
    this.ambiguous = false;
    this.P = { az: 62, el: 4, dist: 120, conf: 0, sigma: 90, trend: 0, ...SCENES[name] };
    if (name === 'BEHIND') this.P.az = wrap360(this.head.yaw + 150);
    this.ringMem.fill(NaN);
    this.peakDb = FLOOR;
    const frac = this.P.ringFrac ?? 1;
    if (this.P.signal || name === 'LOST') {
      for (let b = 0; b < NB; b++) {
        if (frac < 1) {
          const rel = wrap180(b * 5 - this.P.az);
          if (Math.abs(rel) > 180 * frac) continue;
        }
        this.ringMem[b] = this.levelAtYaw(b * 5);
      }
    }
    if (name === 'CAL') {
      this.calLooks.fill(0);
      this.spinAcc = 0;
      this.spin = !!opts.spin;
    }
  }

  nudge(key, v) {
    const P = this.P;
    if (key === 'az') P.az = wrap360(P.az + v);
    else if (key === 'el') P.el = clamp(P.el + v, -89, 89);
    else if (key === 'conf') P.conf = clamp(P.conf + v, 0, 100);
    else if (key === 'dist') P.dist = clamp(P.dist * Math.pow(1.25, v), 1, 8000);
    else if (key === 'sigma') P.sigma = clamp(P.sigma + v, 2, 90);
  }

  levelAt(h) {
    const P = this.P;
    const base = -20 - 20 * Math.log10(P.dist);
    const g = pattern(h, this.meta.ant_az);
    return g.map((x) => base + x);
  }

  levelAtYaw(yaw) {
    const R = rotFromEuler(yaw, 0, 0);
    const h = mulRtV(R, dirFromAzEl(this.P.az, this.P.el));
    return Math.max(...this.levelAt(h));
  }

  frameAt(T, dt) {
    const P = this.P;
    const m = this.meta;
    if (this.scene === 'CAL' && this.spin) this.autoSpin(dt);
    const R = rotFromEuler(this.head.yaw, this.head.pitch, this.head.roll);
    if (this.prevR && dt > 0) {
      const tr = this.prevR[0][0] * R[0][0] + this.prevR[0][1] * R[0][1] + this.prevR[0][2] * R[0][2] +
        this.prevR[1][0] * R[1][0] + this.prevR[1][1] * R[1][1] + this.prevR[1][2] * R[1][2] +
        this.prevR[2][0] * R[2][0] + this.prevR[2][1] * R[2][1] + this.prevR[2][2] * R[2][2];
      const ang = Math.acos(clamp((tr - 1) / 2, -1, 1)) / DEG;
      this.rate = lerp(this.rate, ang / dt, clamp(dt / 0.25));
    }
    this.prevR = R;
    const u = dirFromAzEl(P.az, P.el);
    const h = mulRtV(R, u);
    let ant;
    if (P.signal) {
      ant = this.levelAt(h).map((x, i) => x + 1.2 * Math.sin(T * (1.3 + i * 0.37) + i * 2));
    } else {
      ant = [0, 1, 2, 3].map((i) => FLOOR + 1.5 * Math.sin(T * (2 + i) + i));
    }
    const lvl = Math.max(...ant);
    this.peakDb = Math.max(lvl, this.peakDb - 0.6 * dt);
    const clip = ant.map((x) => x > CLIP_DB);
    const gain = -clamp(lvl + 75, 0, 30);
    if (P.signal) this.ringMem[Math.round(wrap360(this.head.yaw) / 5) % NB] = Math.max(...this.levelAt(h));
    const f = P.fHide ? 99 : clamp(1.25 + (100 - P.conf) / 40, 1.25, 4);
    const dm = P.dist;
    const band = dm < 12 ? 'vnear' : dm < 30 ? 'near' : dm < 300 ? 'mid' : 'far';
    const out = {
      t: T,
      head: { ...this.head },
      fix: { az: P.az, el: P.el, sigma_deg: P.sigma, conf: P.conf, state: P.state, ambiguous: !!this.ambiguous },
      dist: { m: dm, f, trend: P.trend || 0, band: P.state === 'NEAR' ? 'vnear' : band },
      ant,
      clip: P.state === 'NEAR' ? clip.map((c, i) => c || i < 2) : [false, false, false, false],
      suspect: [false, false, P.state === 'STALE', false],
      gain_db: gain,
      level_db: lvl,
      peak_db: this.peakDb,
      ring: this.ringMem.slice(),
      truth: { az: P.az, el: P.el, dist_m: dm },
      screen: P.screen || 'HUNT',
    };
    if (P.state === 'SEARCH' || P.state === 'TURN') out.fix.sigma_deg = Math.max(P.sigma, 60);
    if (this.scene === 'CAL') out.cal = this.calStep(h, dt);
    return out;
  }

  autoSpin(dt) {
    const rate = 30;
    this.spinAcc += rate * dt;
    const turn = Math.floor(this.spinAcc / 360);
    this.head.yaw = wrap180(this.spinAcc);
    const pitchTarget = turn === 2 ? 30 : turn === 3 ? -30 : 0;
    this.head.pitch = lerp(this.head.pitch, pitchTarget, clamp(dt / 0.8));
    if (turn >= 4) this.spin = false;
  }

  calStep(h, dt) {
    const azh = Math.atan2(h[1], h[0]) / DEG;
    const elh = Math.asin(clamp(-h[2], -1, 1)) / DEG;
    const sector = Math.floor(wrap360(azh + 7.5) / 15) % 24;
    const band = elh > 15 ? 0 : elh < -15 ? 2 : 1;
    if (dt > 0 && this.rate < 45) {
      const k = band * 24 + sector;
      this.calLooks[k] = Math.min(4, this.calLooks[k] + dt * 4.4);
    }
    return {
      looks: Array.from(this.calLooks),
      beacon: { az: azh, el: elh },
      rate: this.rate,
      turn: Math.min(4, Math.floor(this.spinAcc / 360) + 1),
    };
  }

  fillCalDemo(frac, turns = 2) {
    for (let band = 0; band < 3; band++) {
      for (let s = 0; s < 24; s++) {
        const lim = band === 1 ? 24 * frac : band === 0 ? 24 * frac * 0.45 : 24 * frac * 0.25;
        this.calLooks[band * 24 + s] = s < lim * 0.7 && band === 1 ? 4 : s < lim ? (band === 1 ? 1 + ((s * 7) % 3) * 0.8 : 1.5 + (s % 2)) : 0;
      }
    }
  }
}

export class TraceSource {
  constructor(json) {
    this.meta = normalizeMeta(json.meta || {});
    this.frames = (json.frames || []).slice().sort((a, b) => a.t - b.t);
    this.duration = this.frames.length ? this.frames[this.frames.length - 1].t : 0;
    this.t0 = this.frames.length ? this.frames[0].t : 0;
    let ring = null, heat = null;
    this.hold = this.frames.map((f) => {
      if (f.ring) ring = f.ring;
      if (f.heat) heat = f.heat;
      return { ring, heat };
    });
  }

  static async load(url) {
    const r = await fetch(url);
    if (!r.ok) throw new Error('trace ' + url + ' ' + r.status);
    return new TraceSource(await r.json());
  }

  find(t) {
    const f = this.frames;
    let lo = 0, hi = f.length - 1;
    while (lo < hi) {
      const mid = (lo + hi + 1) >> 1;
      if (f[mid].t <= t) lo = mid; else hi = mid - 1;
    }
    return lo;
  }

  frameAt(t) {
    const F = this.frames;
    if (!F.length) return { t, head: { yaw: 0, pitch: 0, roll: 0 } };
    t = clamp(t, this.t0, this.duration);
    const i = this.find(t);
    const a = F[i], b = F[Math.min(i + 1, F.length - 1)];
    const k = b.t > a.t ? (t - a.t) / (b.t - a.t) : 0;
    const out = { ...a, t };
    if (a.head && b.head) {
      out.head = {
        yaw: a.head.yaw + wrap180(b.head.yaw - a.head.yaw) * k,
        pitch: lerp(a.head.pitch, b.head.pitch, k),
        roll: lerp(a.head.roll, b.head.roll, k),
      };
    }
    const lerpArr = (x, y) => (Array.isArray(x) && Array.isArray(y) && x.length === y.length ? x.map((v, n) => (typeof v === 'number' && typeof y[n] === 'number' ? lerp(v, y[n], k) : v)) : x);
    if (a.ant) out.ant = lerpArr(a.ant, b.ant);
    for (const key of ['level_db', 'peak_db', 'gain_db']) if (typeof a[key] === 'number' && typeof b[key] === 'number') out[key] = lerp(a[key], b[key], k);
    if (a.fix && b.fix && a.fix.state === b.fix.state && typeof a.fix.az === 'number' && typeof b.fix.az === 'number') {
      out.fix = {
        ...a.fix,
        az: a.fix.az + wrap180(b.fix.az - a.fix.az) * k,
        el: lerp(a.fix.el, b.fix.el, k),
        sigma_deg: lerp(a.fix.sigma_deg, b.fix.sigma_deg, k),
        conf: lerp(a.fix.conf, b.fix.conf, k),
      };
    }
    if (a.dist && b.dist && a.dist.m > 0 && b.dist.m > 0) out.dist = { ...a.dist, m: Math.exp(lerp(Math.log(a.dist.m), Math.log(b.dist.m), k)), f: lerp(a.dist.f, b.dist.f, k) };
    if (!out.ring && this.hold[i].ring) out.ring = this.hold[i].ring;
    if (!out.heat && this.hold[i].heat) out.heat = this.hold[i].heat;
    return out;
  }
}
