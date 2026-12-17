import { clamp } from './math3.js';
import { pickMove, pickTune } from './screens.js';

const STATE_KEYS = { 1: 'SEARCH', 2: 'TURN', 3: 'FIX', 4: 'BEHIND', 5: 'NEAR', 6: 'LOST', 7: 'NOCAL', 8: 'STALE', 9: 'PICK', 0: 'CAL' };

export function initDev(app, { hidden }) {
  const hud = app.hud;
  const panel = document.getElementById('dev');
  const toggle = document.getElementById('devtoggle');
  const body = document.getElementById('devbody');
  if (hidden) {
    panel.style.display = 'none';
    toggle.style.display = 'none';
  }
  toggle.onclick = () => panel.classList.toggle('collapsed');

  const canvas = document.getElementById('hud');
  let drag = null;
  canvas.addEventListener('pointerdown', (e) => {
    canvas.setPointerCapture(e.pointerId);
    const h = app.getHead();
    drag = { x: e.clientX, y: e.clientY, yaw: h.yaw, pitch: h.pitch, roll: h.roll, shift: e.shiftKey };
  });
  canvas.addEventListener('pointermove', (e) => {
    if (!drag) return;
    const dx = e.clientX - drag.x, dy = e.clientY - drag.y;
    if (drag.shift) app.setHead(undefined, undefined, drag.roll + dx * 0.3);
    else app.setHead(drag.yaw + dx * 0.25, drag.pitch - dy * 0.25);
  });
  canvas.addEventListener('pointerup', () => { drag = null; });

  const nudgeTarget = (key, v) => {
    if (app.mode === 'manual') app.manual.nudge(key, v);
  };

  addEventListener('keydown', (e) => {
    if (e.target && ['INPUT', 'SELECT', 'TEXTAREA'].includes(e.target.tagName) && e.target.type !== 'range') return;
    const k = e.key;
    const h = app.getHead();
    const step = e.shiftKey ? 15 : 3;
    if (/^[0-9]$/.test(k)) { app.setScene(STATE_KEYS[+k]); e.preventDefault(); return; }
    if (hud.screen === 'PICK' && ['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].includes(k)) {
      if (k === 'ArrowLeft') pickMove(hud, -1);
      else if (k === 'ArrowRight') pickMove(hud, 1);
      else pickTune(hud, k === 'ArrowUp' ? 1 : -1);
      e.preventDefault();
      return;
    }
    switch (k) {
      case 'ArrowLeft': app.setHead(h.yaw - step); break;
      case 'ArrowRight': app.setHead(h.yaw + step); break;
      case 'ArrowUp': app.setHead(undefined, h.pitch + step); break;
      case 'ArrowDown': app.setHead(undefined, h.pitch - step); break;
      case 'q': case 'Q': app.setHead(undefined, undefined, h.roll - step); break;
      case 'e': case 'E': app.setHead(undefined, undefined, h.roll + step); break;
      case 'r': case 'R': app.setHead(0, 0, 0); break;
      case 'a': case 'A': nudgeTarget('az', -5); break;
      case 'd': case 'D': nudgeTarget('az', 5); break;
      case 'w': case 'W': nudgeTarget('el', 5); break;
      case 's': case 'S': nudgeTarget('el', -5); break;
      case '[': nudgeTarget('conf', -10); break;
      case ']': nudgeTarget('conf', 10); break;
      case '-': nudgeTarget('dist', 1); break;
      case '=': case '+': nudgeTarget('dist', -1); break;
      case ',': nudgeTarget('sigma', -3); break;
      case '.': nudgeTarget('sigma', 3); break;
      case 'm': case 'M': {
        const o = ['heading', 'north', 'off'];
        hud.cfg.minimap = o[(o.indexOf(hud.cfg.minimap) + 1) % 3];
        break;
      }
      case 'x': case 'X': {
        const o = ['3D', 'Flat', 'Off'];
        hud.cfg.arrow = o[(o.indexOf(hud.cfg.arrow) + 1) % 3];
        break;
      }
      case 'z': case 'Z': hud.cfg.strip = !hud.cfg.strip; break;
      case 'b': case 'B': hud.cfg.backdrop = !hud.cfg.backdrop; break;
      case 'g': case 'G': hud.debug = !hud.debug; break;
      case 'Home': hud.rezero(); break;
      case 'p': case 'P': panel.classList.toggle('collapsed'); break;
      case ' ':
        if (app.mode === 'trace') app.playing = !app.playing;
        else if (hud.screen === 'CAL') app.manual.spin = !app.manual.spin;
        e.preventDefault();
        break;
      default: return;
    }
    syncPanel();
  });

  const rows = [];
  const mk = (tag, attrs = {}, text) => {
    const el = document.createElement(tag);
    Object.assign(el, attrs);
    if (text) el.textContent = text;
    return el;
  };
  const section = (title) => body.appendChild(mk('h4', {}, title));
  const slider = (label, min, max, step, get, set, fmt = (v) => v.toFixed(0)) => {
    const row = mk('label', { className: 'row' });
    const sp = mk('span', {}, label);
    const inp = mk('input', { type: 'range', min, max, step });
    const val = mk('output');
    inp.oninput = () => { set(+inp.value); val.textContent = fmt(+inp.value); };
    row.append(sp, inp, val);
    body.appendChild(row);
    rows.push(() => { if (document.activeElement !== inp) { const v = get(); inp.value = v; val.textContent = fmt(v); } });
  };
  const select = (label, opts, get, set) => {
    const row = mk('label', { className: 'row' });
    const sel = mk('select');
    for (const o of opts) sel.appendChild(mk('option', { value: o }, String(o)));
    sel.onchange = () => set(sel.value);
    row.append(mk('span', {}, label), sel);
    body.appendChild(row);
    rows.push(() => { if (document.activeElement !== sel) sel.value = String(get()); });
  };
  const check = (label, get, set) => {
    const row = mk('label', { className: 'row' });
    const c = mk('input', { type: 'checkbox' });
    c.onchange = () => set(c.checked);
    row.append(mk('span', {}, label), c);
    body.appendChild(row);
    rows.push(() => { c.checked = !!get(); });
  };

  section('State  (keys 1 to 9, 0)');
  const grid = mk('div', { className: 'grid' });
  Object.entries(STATE_KEYS).forEach(([k, n]) => {
    const b = mk('button', {}, k + ' ' + n);
    b.onclick = () => app.setScene(n);
    grid.appendChild(b);
  });
  body.appendChild(grid);

  section('Head  (arrows, Q E, drag)');
  slider('yaw', -180, 180, 1, () => app.getHead().yaw, (v) => app.setHead(v));
  slider('pitch', -89, 89, 1, () => app.getHead().pitch, (v) => app.setHead(undefined, v));
  slider('roll', -89, 89, 1, () => app.getHead().roll, (v) => app.setHead(undefined, undefined, v));

  section('Target  (A D W S [ ] - = , .)');
  const P = () => app.manual.P;
  slider('az', 0, 360, 1, () => P().az, (v) => { app.manual.P.az = v; });
  slider('el', -89, 89, 1, () => P().el, (v) => { app.manual.P.el = v; });
  slider('dist m', 0, 1, 0.01, () => Math.log10(P().dist) / 4, (v) => { app.manual.P.dist = Math.pow(10, v * 4); }, (v) => Math.pow(10, v * 4).toFixed(0));
  slider('conf', 0, 100, 1, () => P().conf, (v) => { app.manual.P.conf = v; });
  slider('sigma', 2, 90, 1, () => P().sigma, (v) => { app.manual.P.sigma = v; });

  section('Settings');
  select('arrow', ['3D', 'Flat', 'Off'], () => hud.cfg.arrow, (v) => { hud.cfg.arrow = v; });
  select('arrow color', ['Cyan', 'Green', 'Amber'], () => hud.cfg.arrowColor, (v) => { hud.cfg.arrowColor = v; });
  slider('arrow size', 0.8, 1.6, 0.05, () => hud.cfg.arrowSize, (v) => { hud.cfg.arrowSize = v; }, (v) => v.toFixed(2));
  select('minimap', ['heading', 'north', 'off'], () => hud.cfg.minimap, (v) => { hud.cfg.minimap = v; });
  select('map range', ['Auto', '100 m', '1 km', '5 km'], () => hud.cfg.mapRange, (v) => { hud.cfg.mapRange = v; });
  select('map size', ['S', 'M', 'L'], () => hud.cfg.mapSize, (v) => { hud.cfg.mapSize = v; });
  select('peak hold', [0, 5, 30, 60], () => hud.cfg.peakHold, (v) => { hud.cfg.peakHold = +v; });
  select('level', ['dB', 'dBm'], () => hud.cfg.level, (v) => { hud.cfg.level = v; });
  select('units', ['m', 'ft'], () => hud.cfg.units, (v) => { hud.cfg.units = v; });
  check('bars', () => hud.cfg.bars, (v) => { hud.cfg.bars = v; });
  check('strip', () => hud.cfg.strip, (v) => { hud.cfg.strip = v; });
  check('backdrop', () => hud.cfg.backdrop, (v) => { hud.cfg.backdrop = v; });
  check('boxes', () => hud.debug, (v) => { hud.debug = v; });

  section('Trace');
  const urlRow = mk('div', { className: 'row' });
  const url = mk('input', { type: 'text', value: 'trace.json' });
  const load = mk('button', {}, 'load');
  load.onclick = () => app.loadTrace(url.value).catch((e) => alert(e));
  urlRow.append(url, load);
  body.appendChild(urlRow);
  const tr = mk('div', { className: 'row' });
  const play = mk('button', {}, 'play');
  play.onclick = () => { app.playing = !app.playing; };
  const tm = mk('input', { type: 'range', min: 0, max: 1, step: 0.01, value: 0 });
  tm.oninput = () => { if (app.trace) app.tp = app.trace.t0 + +tm.value * (app.trace.duration - app.trace.t0); };
  const tout = mk('output');
  tr.append(play, tm, tout);
  body.appendChild(tr);
  select('speed', [0.25, 0.5, 1, 2, 4], () => app.speed, (v) => { app.speed = +v; });
  rows.push(() => {
    play.textContent = app.playing ? 'pause' : 'play';
    if (app.trace && document.activeElement !== tm) {
      tm.value = (app.tp - app.trace.t0) / Math.max(1e-6, app.trace.duration - app.trace.t0);
    }
    tout.textContent = app.mode === 'trace' ? app.tp.toFixed(1) + ' s' : 'manual';
  });
  const act = mk('div', { className: 'grid' });
  const rz = mk('button', {}, 're-zero (Home)');
  rz.onclick = () => hud.rezero();
  const rh = mk('button', {}, 'reset head (R)');
  rh.onclick = () => app.setHead(0, 0, 0);
  act.append(rz, rh);
  body.appendChild(act);

  function syncPanel() { for (const r of rows) r(); }
  setInterval(syncPanel, 200);
  syncPanel();
}
