import { DEG, clamp, wrap180, wrap360, mulberry32 } from './math3.js';
import { COL, font, rgb, plate, roundRect, mix } from './theme.js';
import { icon } from './icons.js';
import { raceChannel } from './frame.js';

const SP = { x: 360, y: 300, w: 1200, h: 300, n: 160, f0: 5100, step: 5 };

export function makeSpectrum() {
  const rng = mulberry32(11);
  const mean = [], peak = [];
  for (let i = 0; i < SP.n; i++) {
    const m = -96 + rng() * 3;
    mean.push(m);
    peak.push(m + 1 + rng() * 2);
  }
  const add = (mhz, lvl, wd, burst = 0) => {
    const c = (mhz - SP.f0) / SP.step;
    for (let i = 0; i < SP.n; i++) {
      const d = (i - c) / wd;
      const a = Math.exp(-0.5 * d * d);
      mean[i] = Math.max(mean[i], -96 + (lvl - -96) * a);
      peak[i] = Math.max(peak[i], -96 + (lvl + burst - -96) * a);
    }
  };
  add(5806, -54, 0.9, 2);
  add(5732, -80, 0.9, 30);
  add(5865, -64, 2.4, 6);
  add(5658, -78, 0.9, 3);
  add(5880, -70, 0.9, 2);
  add(5385, -86, 3, 4);
  return { mean, peak };
}

export function findSignals(sp) {
  const out = [];
  const m = sp.mean;
  for (let i = 1; i < m.length - 1; i++) {
    if (m[i] < -88) continue;
    let ok = true;
    for (let k = -3; k <= 3; k++) if (m[i + k] !== undefined && m[i + k] > m[i]) ok = false;
    if (ok) out.push({ i, mhz: SP.f0 + i * SP.step, lvl: m[i], name: raceChannel(SP.f0 + i * SP.step) });
  }
  out.sort((a, b) => b.lvl - a.lvl);
  return out;
}

export function pickUpdate(hud) {
  if (!hud.pickData) {
    const sp = hud.frame.spectrum && hud.frame.spectrum.mean ? hud.frame.spectrum : makeSpectrum();
    hud.pickData = { sp, found: findSignals(sp) };
    let bi = 0, bd = 1e9;
    hud.pickData.found.forEach((s, k) => {
      const d = Math.abs(s.mhz - hud.meta.freq_mhz);
      if (d < bd) { bd = d; bi = k; }
    });
    hud.pickSel = bi;
  }
}

export function pickMove(hud, dir) {
  if (!hud.pickData) return;
  const n = hud.pickData.found.length;
  if (!n) return;
  hud.pickSel = (hud.pickSel + dir + n) % n;
  hud.meta.freq_mhz = hud.pickData.found[hud.pickSel].mhz;
}

export function pickTune(hud, steps) {
  hud.meta.freq_mhz = clamp(hud.meta.freq_mhz + steps * 5, 5100, 5900);
}

export function drawPick(ctx, hud) {
  const meta = hud.meta;
  hud.drawChannelChip(ctx);
  const d = hud.pickData;
  const found = d.found;
  plate(ctx, 1344, 106, 400, 56);
  icon(ctx, 'pick', 1358, 114, 40, rgb(COL.cyan), 2.2);
  hud.txt(ctx, String(found.length), 1344 + 400 - 18, 135, 34, COL.text, 'right', 700, 'chip:found');
  hud.box('L:state', 1344, 106, 400, 56);

  ctx.font = font(72, 700);
  const fw = ctx.measureText(String(meta.freq_mhz)).width;
  ctx.font = font(36, 600);
  const uw = ctx.measureText('MHz').width;
  const x0 = 960 - (fw + 14 + uw) / 2;
  hud.txt(ctx, String(meta.freq_mhz), x0, 236, 72, COL.text, 'left', 700, 'L:bigfreq');
  hud.txt(ctx, 'MHz', x0 + fw + 14, 248, 36, COL.dim, 'left', 600, 'L:bigunit');

  plate(ctx, SP.x, SP.y, SP.w, SP.h, 14);
  const lo = -98, hi = -48;
  const bw = SP.w / SP.n;
  const sel = found[hud.pickSel];
  const ph = SP.h - 24;
  ctx.save();
  roundRect(ctx, SP.x, SP.y, SP.w, SP.h, 14);
  ctx.clip();
  ctx.strokeStyle = 'rgba(120,170,200,0.14)';
  ctx.lineWidth = 1.5;
  for (let g = 1; g < 4; g++) {
    const gy = SP.y + SP.h - 8 - (ph * g) / 4;
    ctx.beginPath(); ctx.moveTo(SP.x + 6, gy); ctx.lineTo(SP.x + SP.w - 6, gy); ctx.stroke();
  }
  for (let i = 0; i < SP.n; i++) {
    const m = clamp((d.sp.mean[i] - lo) / (hi - lo));
    const p = clamp((d.sp.peak[i] - lo) / (hi - lo));
    const x = SP.x + i * bw;
    const hm = m * ph, hp = p * ph;
    const g = ctx.createLinearGradient(0, SP.y + SP.h - 8 - hm, 0, SP.y + SP.h - 8);
    g.addColorStop(0, 'rgba(70,225,255,0.95)');
    g.addColorStop(1, 'rgba(25,80,200,0.75)');
    ctx.fillStyle = g;
    ctx.fillRect(x + 1, SP.y + SP.h - 8 - hm, bw - 2, hm);
    ctx.fillStyle = 'rgba(255,255,255,0.9)';
    ctx.fillRect(x + 1, SP.y + SP.h - 8 - hp - 3, bw - 2, 3);
  }
  const sx = SP.x + (((hud.T % 8) / 8) * SP.w);
  const sg = ctx.createLinearGradient(sx - 90, 0, sx, 0);
  sg.addColorStop(0, 'rgba(120,230,255,0)');
  sg.addColorStop(1, 'rgba(120,230,255,0.18)');
  ctx.fillStyle = sg;
  ctx.fillRect(sx - 90, SP.y, 90, SP.h);
  ctx.fillStyle = 'rgba(200,245,255,0.8)';
  ctx.fillRect(sx - 1, SP.y, 2, SP.h);
  const cxp = SP.x + ((meta.freq_mhz - SP.f0) / (SP.n * SP.step)) * SP.w + bw / 2;
  ctx.strokeStyle = rgb(COL.amber, 0.95);
  ctx.lineWidth = 3;
  ctx.setLineDash([10, 7]);
  ctx.beginPath(); ctx.moveTo(cxp, SP.y + 8); ctx.lineTo(cxp, SP.y + SP.h - 8); ctx.stroke();
  ctx.setLineDash([]);
  ctx.restore();
  hud.box('L:spectrum', SP.x, SP.y, SP.w, SP.h);

  found.slice(0, 6).forEach((s, k) => {
    const x = SP.x + s.i * bw + bw / 2;
    const p = clamp((d.sp.peak[s.i] - lo) / (hi - lo));
    const top = SP.y + SP.h - 8 - p * ph - 3;
    const by = Math.max(SP.y + 34, top - 28);
    const on = k === hud.pickSel;
    ctx.beginPath(); ctx.arc(x, by, 19, 0, Math.PI * 2);
    ctx.fillStyle = on ? rgb(COL.cyan) : 'rgba(6,14,26,0.9)';
    ctx.fill();
    ctx.lineWidth = 2.5;
    ctx.strokeStyle = on ? 'rgba(255,255,255,0.9)' : rgb(COL.cyan, 0.7);
    ctx.stroke();
    ctx.font = font(28, 700);
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillStyle = on ? '#03121c' : COL.text;
    ctx.fillText(String(k + 1), x, by + 1);
    if (s.name) {
      ctx.font = font(28, 700);
      const w = ctx.measureText(s.name).width;
      const ny = by - 38;
      ctx.lineWidth = 6;
      ctx.strokeStyle = 'rgba(3,8,14,0.85)';
      ctx.strokeText(s.name, x, ny);
      ctx.fillStyle = on ? rgb(COL.cyan) : COL.dim;
      ctx.fillText(s.name, x, ny);
      hud.box('txt:name' + k, x - w / 2, ny - 14, w, 28, false);
    }
  });

  for (const mhz of [5100, 5500, 5900]) {
    const x = SP.x + ((mhz - SP.f0) / (SP.n * SP.step)) * SP.w;
    const al = mhz === 5100 ? 'left' : mhz === 5900 ? 'right' : 'center';
    hud.txt(ctx, String(mhz), x, SP.y + SP.h + 28, 28, COL.dim, al, 600, 'L:axis' + mhz);
  }

  const tiles = [['learn', 780], ['range', 960], ['antennas', 1140]];
  for (const [ic, cx] of tiles) {
    plate(ctx, cx - 48, 700, 96, 96, 18);
    icon(ctx, ic, cx - 29, 700 + 19, 58, rgb(COL.cyan, 0.92), 1.9);
    hud.box('L:tile' + ic, cx - 48, 700, 96, 96);
  }
  hud.drawLevelBar(ctx);
}

const CAL = { cx: 960, cy: 520, bands: [[70, 140], [140, 250], [250, 320]] };
const CAL_COL = [null, [30, 80, 190], [35, 135, 255], [40, 215, 255], [150, 245, 255]];

export function elToR(el) {
  const [b0, b1, b2] = CAL.bands;
  if (el >= 15) return b0[0] + ((90 - Math.min(el, 90)) / 75) * (b0[1] - b0[0]);
  if (el >= -15) return b1[0] + ((15 - el) / 30) * (b1[1] - b1[0]);
  return b2[0] + ((-15 - Math.max(el, -90)) / 75) * (b2[1] - b2[0]);
}

function sector(ctx, cx, cy, r0, r1, a0, a1) {
  ctx.beginPath();
  ctx.arc(cx, cy, r1, a0, a1);
  ctx.arc(cx, cy, r0, a1, a0, true);
  ctx.closePath();
}

export function calStats(looks) {
  const band = [0, 0, 0];
  for (let b = 0; b < 3; b++) {
    let n = 0;
    for (let s = 0; s < 24; s++) if (looks[b * 24 + s] >= 4) n++;
    band[b] = n / 24;
  }
  const total = (band[0] + band[1] + band[2]) / 3;
  const done = band[1] >= 1 && (band[0] + band[2]) / 2 >= 0.85;
  return { band, total, done };
}

export function drawCal(ctx, hud) {
  const f = hud.frame;
  const meta = hud.meta;
  const cal = f.cal || { looks: new Array(72).fill(0), beacon: { az: 0, el: 0 }, rate: 0, turn: 1 };
  hud.drawChannelChip(ctx);
  const st = calStats(cal.looks);
  plate(ctx, 1344, 106, 400, 56);
  icon(ctx, 'learn', 1358, 114, 40, rgb(st.done ? COL.green : COL.cyan), 2.2);
  for (let i = 0; i < 4; i++) {
    const on = i < (cal.turn || 1);
    ctx.beginPath(); ctx.arc(1432 + i * 30, 134, 8, 0, Math.PI * 2);
    ctx.fillStyle = on ? rgb(COL.cyan, 0.95) : 'rgba(127,155,176,0.25)';
    ctx.fill();
  }
  hud.txt(ctx, Math.round(st.total * 100) + '%', 1344 + 400 - 18, 135, 34, st.done ? rgb(COL.green) : COL.text, 'right', 700, 'chip:pct');
  hud.box('L:state', 1344, 106, 400, 56);

  const { cx, cy, bands } = CAL;
  ctx.lineWidth = 2;
  for (let b = 0; b < 3; b++) {
    const [r0, r1] = bands[b];
    for (let s = 0; s < 24; s++) {
      const l = cal.looks[b * 24 + s] || 0;
      const step = Math.min(4, Math.floor(l));
      const frac = l - Math.floor(l);
      const a0 = (s * 15 - 7.5 + 1.1 - 90) * DEG, a1 = (s * 15 + 7.5 - 1.1 - 90) * DEG;
      sector(ctx, cx, cy, r0 + 2, r1 - 2, a0, a1);
      if (step > 0 || frac > 0) {
        const c = step >= 4 ? CAL_COL[4] : mix(CAL_COL[Math.max(1, step)], CAL_COL[Math.min(4, step + 1)], step === 0 ? 0 : frac);
        const a = step >= 4 ? 0.95 : step === 0 ? 0.15 + 0.35 * frac : 0.4 + 0.1 * step;
        ctx.fillStyle = rgb(c, a);
        ctx.fill();
      }
      ctx.strokeStyle = step >= 4 ? 'rgba(220,255,255,0.8)' : 'rgba(110,160,200,0.38)';
      ctx.stroke();
    }
  }
  ctx.strokeStyle = 'rgba(200,235,255,0.5)';
  ctx.lineWidth = 3;
  ctx.beginPath(); ctx.moveTo(cx, cy - bands[0][0] + 10); ctx.lineTo(cx, cy - bands[2][1] - 18); ctx.stroke();
  hud.drawHeadIcon(ctx, cx, cy, 1.6);
  const bz = cal.beacon;
  const r = elToR(bz.el);
  const a = (bz.az - 90) * DEG;
  const bx = cx + Math.cos(a) * r, by = cy + Math.sin(a) * r;
  const pulse = 0.5 + 0.5 * Math.sin(hud.T * 5);
  ctx.lineWidth = 4;
  ctx.strokeStyle = rgb(COL.amber, 0.5 + 0.4 * pulse);
  ctx.beginPath(); ctx.arc(bx, by, 20 + 5 * pulse, 0, Math.PI * 2); ctx.stroke();
  ctx.fillStyle = '#fff';
  ctx.beginPath(); ctx.arc(bx, by, 9, 0, Math.PI * 2); ctx.fill();
  ctx.lineWidth = 3;
  ctx.strokeStyle = rgb(COL.amber);
  ctx.stroke();
  hud.box('L:calring', cx - 320, cy - 320, 640, 640);

  let bestOff = null;
  for (let s = 0; s < 24; s++) {
    if ((cal.looks[24 + s] || 0) >= 4) continue;
    const off = wrap180(s * 15 - bz.az);
    if (bestOff === null || Math.abs(off) < Math.abs(bestOff)) bestOff = off;
  }
  if (bestOff !== null && !st.done) {
    const turnRight = bestOff < 0;
    for (let i = 0; i < 3; i++) {
      const al = 0.3 + 0.7 * Math.max(0, Math.sin(hud.T * 6 - i * 0.9));
      const x = turnRight ? cx + 338 + i * 20 : cx - 338 - i * 20;
      icon(ctx, turnRight ? 'chevRight' : 'chevLeft', x - 28, cy - 28, 56, rgb(COL.cyan, al), 2.8);
    }
    hud.box('L:calchev', turnRight ? cx + 320 : cx - 320 - 100, cy - 28, 100, 56);
  } else if (st.done) {
    icon(ctx, 'fix', cx + 350, cy - 28, 56, rgb(COL.green), 2.6);
    hud.box('L:calchev', cx + 340, cy - 28, 80, 56);
  }

  const rows = [['up', st.band[0]], ['level', st.band[1]], ['down', st.band[2]]];
  rows.forEach(([ic, v], i) => {
    const y = 400 + i * 80;
    icon(ctx, ic, 1500, y - 20, 40, COL.dim, 2.2);
    hud.txt(ctx, Math.round(v * 100), 1560, y, 36, v >= 1 ? rgb(COL.green) : COL.text, 'left', 700, 'L:calband' + i);
  });
  hud.box('L:calrows', 1496, 372, 200, 224);

  const rate = cal.rate || 0;
  const x = 660, y = 900, w = 600, h = 24;
  roundRect(ctx, x, y, w, h, 12);
  ctx.fillStyle = 'rgba(6,14,26,0.74)';
  ctx.fill();
  ctx.strokeStyle = COL.plateEdge;
  ctx.lineWidth = 2;
  ctx.stroke();
  const fr = clamp(rate / 90);
  ctx.save();
  roundRect(ctx, x + 4, y + 4, w - 8, h - 8, 8);
  ctx.clip();
  ctx.fillStyle = rate > 45 ? rgb(COL.amber) : rgb(COL.cyan);
  ctx.fillRect(x + 4, y + 4, fr * (w - 8), h - 8);
  ctx.restore();
  ctx.fillStyle = 'rgba(255,255,255,0.9)';
  ctx.fillRect(x + 4 + 0.5 * (w - 8) - 2, y + 1, 4, h - 2);
  hud.box('L:speed', x, y, w, h);
  hud.txt(ctx, String(Math.round(rate)), x + w + 22, y + 12, 28, rate > 45 ? rgb(COL.amber) : COL.dim, 'left', 700, 'L:speednum');
}
