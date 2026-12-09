import { W, H, SAFE } from './theme.js';
import { clamp, wrap180 } from './math3.js';
import { normalizeFrame, normalizeMeta } from './frame.js';
import { ManualSource, TraceSource, SCENE_KEYS } from './source.js';
import { Hud, DEFAULT_CFG } from './hud.js';
import { initDev } from './dev.js';

const q = new URLSearchParams(location.search);
const canvas = document.getElementById('hud');
canvas.width = W;
canvas.height = H;
const ctx = canvas.getContext('2d');

const hud = new Hud();
const manual = new ManualSource({});

export const app = {
  hud,
  defaultCfg: DEFAULT_CFG,
  manual,
  trace: null,
  mode: 'manual',
  playing: true,
  tp: 0,
  speed: 1,
  headOff: { yaw: 0, pitch: 0, roll: 0 },
  frozen: q.get('shot') === '1',
  get source() { return this.mode === 'trace' ? this.trace : this.manual; },
  get meta() { return this.mode === 'trace' ? this.trace.meta : this.manual.meta; },

  setScene(name, opts) {
    this.mode = 'manual';
    const keepHead = this.manual.head;
    this.manual.setScene(name, opts);
    this.manual.head = keepHead;
    hud.reset();
    hud.pickData = null;
    this.render1();
  },

  async loadTrace(url) {
    this.trace = await TraceSource.load(url);
    this.mode = 'trace';
    this.tp = this.trace.t0;
    this.playing = true;
    hud.reset();
    hud.pickData = null;
  },

  setHead(yaw, pitch, roll) {
    const h = this.mode === 'trace' ? this.headOff : this.manual.head;
    if (yaw !== undefined) h.yaw = wrap180(yaw);
    if (pitch !== undefined) h.pitch = clamp(pitch, -89, 89);
    if (roll !== undefined) h.roll = clamp(roll, -89, 89);
  },
  getHead() { return this.mode === 'trace' ? this.headOff : this.manual.head; },

  step(dt) {
    let raw;
    const meta = this.meta;
    if (this.mode === 'trace') {
      const tr = this.trace;
      if (this.playing) {
        this.tp += dt * this.speed;
        if (this.tp > tr.duration) {
          this.tp = tr.t0;
          hud.reset();
        }
      }
      raw = tr.frameAt(this.tp);
      if (raw.head) raw = { ...raw, head: { yaw: raw.head.yaw + this.headOff.yaw, pitch: raw.head.pitch + this.headOff.pitch, roll: raw.head.roll + this.headOff.roll } };
    } else {
      raw = this.manual.frameAt(hud.T, dt);
    }
    hud.update(normalizeFrame(raw, meta), meta, dt);
  },

  render1() {
    this.step(0);
    hud.draw(ctx);
  },

  advance(sec, dt = 1 / 60) {
    const n = Math.round(sec / dt);
    for (let i = 0; i < n; i++) this.step(dt);
  },
  clock(t) { hud.T = t; },
  render() { this.step(0); hud.draw(ctx); },
  boxes() { return hud.boxes; },
  SAFE,
  SCENE_KEYS,
};
window.__fh = app;

function fit() {
  const s = Math.min(innerWidth / W, innerHeight / H);
  canvas.style.width = W * s + 'px';
  canvas.style.height = H * s + 'px';
}
addEventListener('resize', fit);
fit();

if (q.get('cfg')) {
  try { Object.assign(hud.cfg, JSON.parse(q.get('cfg'))); } catch (e) { console.warn(e); }
}
if (q.get('debug') === '1') hud.debug = true;
if (q.get('t') && !q.get('trace')) hud.T = +q.get('t');

initDev(app, { hidden: q.get('panel') === '0' || app.frozen });

async function boot() {
  const tr = q.get('trace');
  if (tr) {
    try { await app.loadTrace(tr); } catch (e) { console.error(e); document.title = 'trace failed'; }
  }
  const st = q.get('state');
  if (st && !tr) app.setScene(st.toUpperCase());
  if (q.get('ts') && app.mode === 'trace') app.tp = +q.get('ts');
  window.__fhReady = true;
  if (app.frozen) { app.render(); return; }
  let last = performance.now();
  const loop = (now) => {
    const dt = clamp((now - last) / 1000, 0, 0.1);
    last = now;
    app.step(dt);
    hud.draw(ctx);
    requestAnimationFrame(loop);
  };
  requestAnimationFrame(loop);
}
boot();
