import { DEG, clamp, lerp, slerp, wrap180, wrap360, dirFromAzEl, azElFromDir, mulRtV, smooth } from './math3.js';
import { W, H, SAFE, F, CAM, COL, font, rgb, mix, plate, roundRect, ramp } from './theme.js';
import { icon } from './icons.js';
import { NB, NR, relAngles, synthHeat, ringNorm, firstHarmonic, raceChannel, fmtLen, BAND_WORD } from './frame.js';
import { arrowBasis, projectArrow, drawArrow, drawFlatArrow } from './arrow.js';
import { drawMap, AUTO_RANGE, radiusOf } from './map.js';
import { drawPick, drawCal, pickUpdate } from './screens.js';

export const DEFAULT_CFG = {
  arrow: '3D',
  arrowColor: 'Cyan',
  arrowSize: 1.3,
  minimap: 'heading',
  mapRange: 'Auto',
  mapSize: 'M',
  peakHold: 30,
  bars: true,
  strip: false,
  level: 'dB',
  units: 'm',
  backdrop: false,
};

const ARROW_COLORS = {
  Cyan: { body: [38, 98, 255], rim: [86, 236, 255] },
  Green: { body: [28, 190, 104], rim: [160, 255, 200] },
  Amber: { body: [255, 140, 20], rim: [255, 224, 130] },
};
const STYLE_GREEN = ARROW_COLORS.Green;
const STYLE_AMBER = ARROW_COLORS.Amber;
const STYLE_GREY = { body: [110, 120, 136], rim: [165, 176, 192] };

const MAP_SCALE = { S: 0.75, M: 1, L: 1.2 };
const MAP_RANGE = { Auto: AUTO_RANGE, '100 m': { dmin: 3, dmax: 100 }, '1 km': { dmin: 3, dmax: 1000 }, '5 km': { dmin: 3, dmax: 5000 } };

const FIXLIKE = new Set(['FIX', 'NEAR', 'STALE', 'BEHIND']);

export class Hud {
  constructor(cfg = {}) {
    this.cfg = { ...DEFAULT_CFG, ...cfg };
    this.T = 0;
    this.boxes = [];
    this.debug = false;
    this.reset();
    this.pickSel = 0;
  }

  reset() {
    this.us = null;
    this.lastFixU = null;
    this.lastConf = 0;
    this.behind = false;
    this.onT = -1;
    this.onTargetPrev = false;
    this.heatH = new Float32Array(NB * NR);
    this.heatNow = new Float32Array(NB * NR);
    this.ringH = new Array(NB).fill(NaN);
    this.peak = null;
    this.peakLevel = -1e9;
    this.zero = 0;
    this.stateT = 0;
    this.prevState = '';
    this.lostT = 0;
    this.arrowA = 0;
    this.col = null;
    this.frame = null;
    this.ds = 'SEARCH';
    this.stale = false;
    this.rel = { az: 0, el: 0, h: [1, 0, 0] };
  }

  rezero() {
    this.heatH.fill(0);
    this.ringH.fill(NaN);
    this.peak = null;
    this.peakLevel = -1e9;
    if (this.frame) this.zero = this.frame.head.yaw;
  }

  update(f, meta, dt) {
    this.T += dt;
    this.frame = f;
    this.meta = meta;
    const raw = f.fix.state;
    this.screen = f.screen;
    const fixlike = FIXLIKE.has(raw);
    if (fixlike) {
      this.lastFixU = f.fix.u;
      this.lastConf = f.fix.conf;
    }
    let tu = f.fix.u;
    if (raw === 'LOST' && this.lastFixU) tu = this.lastFixU;
    if (!this.us) this.us = tu;
    else this.us = slerp(this.us, tu, Math.min(1, dt / 0.15));
    this.rel = relAngles(f.R, this.us);

    if (raw === this.prevState) this.stateT += dt;
    else {
      this.stateT = 0;
      this.prevState = raw;
    }
    this.lostT = raw === 'LOST' ? (f.fix.lost_s ?? this.stateT) : 0;

    if (fixlike && raw !== 'NEAR') {
      const a = Math.abs(this.rel.az);
      this.behind = this.behind ? a > 80 : a > 90;
    } else this.behind = false;
    this.stale = raw === 'STALE';
    this.ds = raw === 'FIX' || raw === 'STALE' ? (this.behind ? 'BEHIND' : raw) : raw;
    if (raw === 'BEHIND') this.ds = 'BEHIND';

    const onTarget = fixlike && !this.behind && Math.abs(this.rel.az) < 5 && Math.abs(this.rel.el) < 10 && f.fix.conf > 50;
    if (onTarget && !this.onTargetPrev) this.onT = 0;
    else if (this.onT >= 0) this.onT += dt;
    this.onTargetPrev = onTarget;
    this.onTarget = onTarget;

    this.updateMaps(f, dt, raw, fixlike);
    this.updateStyle(f, dt);
    if (this.screen === 'PICK') pickUpdate(this, dt);
  }

  updateMaps(f, dt, raw, fixlike) {
    const tau = this.cfg.peakHold;
    const decay = tau > 0 ? Math.exp(-dt / tau) : 0;
    const frozen = raw === 'LOST';
    const range = AUTO_RANGE;
    if (fixlike) {
      if (f.heat) this.heatNow.set(f.heat);
      else synthHeat(this.heatNow, f.fix, f.dist, range);
    } else this.heatNow.fill(0);
    if (!frozen) {
      for (let i = 0; i < this.heatH.length; i++) this.heatH[i] = Math.max(this.heatH[i] * decay, this.heatNow[i]);
    }
    const lo = this.meta.range_db[0], hi = this.meta.range_db[1];
    if (f.ring && !frozen) {
      const rn = ringNorm(f.ring);
      for (let b = 0; b < NB; b++) {
        const v = rn[b];
        if (!Number.isFinite(v)) {
          if (Number.isFinite(this.ringH[b])) this.ringH[b] *= decay;
          continue;
        }
        this.ringH[b] = Number.isFinite(this.ringH[b]) ? Math.max(this.ringH[b] * decay, v) : v;
      }
    }
    if (fixlike && f.level > this.peakLevel - 0.5) {
      let bi = 0, bv = -1;
      for (let i = 0; i < this.heatNow.length; i++) if (this.heatNow[i] > bv) { bv = this.heatNow[i]; bi = i; }
      if (bv > 0.5) {
        this.peak = { b: Math.floor(bi / NR), j: bi % NR };
        this.peakLevel = Math.max(this.peakLevel, f.level);
      }
    }
  }

  updateStyle(f, dt) {
    const base = ARROW_COLORS[this.cfg.arrowColor] || ARROW_COLORS.Cyan;
    let tgt = base;
    const conf = this.ds === 'LOST' ? this.lastConf : f.fix.conf;
    if (this.ds === 'BEHIND') tgt = STYLE_AMBER;
    if (this.onTarget) tgt = STYLE_GREEN;
    const low = conf < 20 || this.ds === 'TURN';
    if (low || this.ds === 'LOST') tgt = STYLE_GREY;
    if (!this.col) this.col = { body: tgt.body.slice(), rim: tgt.rim.slice() };
    const k = clamp(dt / 0.18);
    this.col.body = mix(this.col.body, tgt.body, k);
    this.col.rim = mix(this.col.rim, tgt.rim, k);
    const show = ['FIX', 'BEHIND', 'NEAR', 'STALE', 'LOST', 'TURN'].includes(this.ds) ? 1 : 0;
    this.arrowA = lerp(this.arrowA, show, clamp(dt / 0.25));
  }

  box(id, x, y, w, h, free = false) {
    this.boxes.push({ id, x0: x, y0: y, x1: x + w, y1: y + h, free });
  }

  txt(ctx, s, x, y, px, color, align = 'left', weight = 600, id = null) {
    ctx.font = font(px, weight);
    ctx.textAlign = align;
    ctx.textBaseline = 'middle';
    ctx.fillStyle = color;
    ctx.fillText(s, x, y);
    const w = ctx.measureText(s).width;
    const x0 = align === 'left' ? x : align === 'right' ? x - w : x - w / 2;
    this.boxes.push({ id: id || 'txt:' + s, x0, y0: y - px * 0.5, x1: x0 + w, y1: y + px * 0.5, text: true, px });
    return w;
  }

  draw(ctx) {
    this.boxes = [];
    const f = this.frame;
    if (!f) return;
    ctx.save();
    ctx.fillStyle = '#03060b';
    ctx.fillRect(0, 0, W, H);
    if (this.cfg.backdrop) this.drawBackdrop(ctx);
    if (this.screen === 'PICK') drawPick(ctx, this);
    else if (this.screen === 'CAL') drawCal(ctx, this);
    else this.drawHunt(ctx);
    if (this.debug) this.drawDebug(ctx);
    ctx.restore();
  }

  drawBackdrop(ctx) {
    const g = ctx.createLinearGradient(0, 0, 0, H);
    g.addColorStop(0, '#3a4d66');
    g.addColorStop(0.5, '#8aa0b4');
    g.addColorStop(0.5, '#4d5a3c');
    g.addColorStop(1, '#222a1a');
    ctx.fillStyle = g;
    ctx.fillRect(0, 0, W, H);
    ctx.fillStyle = 'rgba(0,0,0,0.2)';
    ctx.fillRect(0, 0, W, H);
  }

  drawDebug(ctx) {
    ctx.strokeStyle = 'rgba(255,0,200,0.5)';
    ctx.lineWidth = 1;
    ctx.strokeRect(SAFE.x, SAFE.y, SAFE.w, SAFE.h);
    for (const b of this.boxes) {
      ctx.strokeStyle = b.text ? 'rgba(255,255,0,0.4)' : 'rgba(0,255,120,0.5)';
      ctx.strokeRect(b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0);
    }
  }

  stateColor() {
    switch (this.ds) {
      case 'BEHIND': case 'NOCAL': case 'STALE': return COL.amber;
      case 'LOST': return COL.grey;
      case 'SEARCH': return [120, 170, 200];
      default: return this.onTarget ? COL.green : COL.cyan;
    }
  }

  drawHunt(ctx) {
    const f = this.frame;
    this.drawHorizon(ctx);
    this.drawReticle(ctx);
    if (this.cfg.minimap !== 'off') this.drawMapBlock(ctx);
    this.drawArrowBlock(ctx);
    this.drawChips(ctx);
    this.drawMessage(ctx);
    this.drawDistance(ctx);
    this.drawLevelBar(ctx);
    this.drawLadder(ctx);
    if (this.cfg.bars) this.drawBars(ctx);
    this.drawHeadIcon(ctx);
    this.drawGainText(ctx);
    if (this.cfg.strip) this.drawStrip(ctx);
    if (this.ds === 'BEHIND') this.drawEdgeChevrons(ctx);
  }

  project(h) {
    if (h[0] < 0.05) return null;
    return [960 + (F * h[1]) / h[0], 540 + (F * h[2]) / h[0]];
  }

  drawHorizon(ctx) {
    const f = this.frame;
    const R = f.R;
    ctx.save();
    ctx.beginPath();
    ctx.rect(SAFE.x, 176, SAFE.w, 394);
    ctx.clip();
    const yaw = f.head.yaw;
    ctx.strokeStyle = 'rgba(120,200,235,0.30)';
    ctx.lineWidth = 2;
    ctx.beginPath();
    let pen = false;
    for (let a = -60; a <= 60; a += 1) {
      const p = this.project(mulRtV(R, dirFromAzEl(yaw + a, 0)));
      if (!p) { pen = false; continue; }
      if (pen) ctx.lineTo(p[0], p[1]); else ctx.moveTo(p[0], p[1]);
      pen = true;
    }
    ctx.stroke();
    ctx.lineWidth = 2;
    const start = Math.ceil((yaw - 40) / 5) * 5;
    for (let a = start; a <= yaw + 40; a += 5) {
      const big = ((a % 45) + 45) % 45 === 0;
      const mid = ((a % 15) + 15) % 15 === 0;
      const p0 = this.project(mulRtV(R, dirFromAzEl(a, 0)));
      const p1 = this.project(mulRtV(R, dirFromAzEl(a, big ? 1.4 : mid ? 0.9 : 0.45)));
      if (!p0 || !p1) continue;
      ctx.strokeStyle = big ? 'rgba(150,225,255,0.6)' : mid ? 'rgba(120,200,235,0.4)' : 'rgba(120,200,235,0.22)';
      ctx.beginPath(); ctx.moveTo(p0[0], p0[1]); ctx.lineTo(p1[0], p1[1]); ctx.stroke();
    }
    ctx.restore();
    this.box('horizon', SAFE.x, 540 - 2, SAFE.w, 4, true);
  }

  drawReticle(ctx) {
    const f = this.frame;
    if (!['FIX', 'NEAR', 'STALE', 'LOST', 'BEHIND'].includes(this.ds) || this.behind) return;
    const p = this.project(this.rel.h);
    if (!p || p[0] < SAFE.x || p[0] > SAFE.x + SAFE.w || p[1] < 176 || p[1] > 570) return;
    const conf = this.ds === 'LOST' ? this.lastConf : f.fix.conf;
    const sigma = this.ds === 'LOST' ? Math.max(f.fix.sigma, 20) : f.fix.sigma;
    const rad = clamp(Math.max(40, F * Math.tan(clamp(sigma, 0, 80) * DEG)), 40, 420);
    const col = this.onTarget ? COL.green : this.ds === 'LOST' ? COL.grey : COL.cyan;
    const a = this.ds === 'LOST' ? 0.45 : 0.35 + 0.5 * (conf / 100);
    ctx.save();
    ctx.beginPath();
    ctx.rect(SAFE.x, 176, SAFE.w, 394);
    ctx.clip();
    ctx.lineWidth = 3;
    ctx.strokeStyle = rgb(col, a * 0.8);
    if (conf < 40 || this.ds === 'LOST') ctx.setLineDash([16, 12]);
    ctx.beginPath(); ctx.arc(p[0], p[1], rad, 0, Math.PI * 2); ctx.stroke();
    ctx.setLineDash([]);
    ctx.lineWidth = 3;
    ctx.strokeStyle = rgb(col, Math.min(1, a + 0.2));
    const r0 = 10, r1 = 26;
    ctx.beginPath();
    ctx.moveTo(p[0] - r1, p[1]); ctx.lineTo(p[0] - r0, p[1]);
    ctx.moveTo(p[0] + r0, p[1]); ctx.lineTo(p[0] + r1, p[1]);
    ctx.moveTo(p[0], p[1] - r1); ctx.lineTo(p[0], p[1] - r0);
    ctx.moveTo(p[0], p[1] + r0); ctx.lineTo(p[0], p[1] + r1);
    ctx.stroke();
    ctx.beginPath(); ctx.arc(p[0], p[1], 3, 0, Math.PI * 2); ctx.fillStyle = rgb(col, 0.9); ctx.fill();
    ctx.restore();
    this.box('reticle', p[0] - 26, p[1] - 26, 52, 52, true);
  }

  drawArrowBlock(ctx) {
    const f = this.frame;
    const T = this.T;
    const cfg = this.cfg;
    if (cfg.arrow === 'Off') return;
    const ds = this.ds;
    if (ds === 'SEARCH') {
      icon(ctx, 'search', 960 - 80, 330 - 80, 160, 'rgba(120,170,200,0.32)', 1.3);
      this.box('arrow', 700, 150, 520, 360, true);
      return;
    }
    if (ds === 'NOCAL') {
      const harm = firstHarmonic(this.ringH.map((v) => v));
      if (harm !== null) {
        const psi = wrap180(harm - f.head.yaw);
        const st = { body: STYLE_AMBER.body, rim: STYLE_AMBER.rim, alpha: 0.5, outline: true, dash: true };
        drawFlatArrow(ctx, psi, 960, 330, 150, st);
      }
      this.box('arrow', 700, 150, 520, 360, true);
      return;
    }
    if (this.arrowA < 0.02) return;
    const conf = ds === 'LOST' ? this.lastConf : f.fix.conf;
    const sigma = clamp(f.fix.sigma, 0, 60);
    let us = this.us;
    const swayAmp = ds === 'LOST' ? 0 : sigma;
    const sw = swayAmp * Math.sin(2 * Math.PI * 0.5 * T);
    if (sw !== 0) {
      const [az, el] = azElFromDir(us);
      us = dirFromAzEl(az + sw, el);
    }
    const bob = 8 * Math.sin(2 * Math.PI * 0.8 * T);
    let pulse = 1;
    if (this.onT >= 0 && this.onT < 0.5) pulse = 1 + 0.12 * Math.sin(Math.PI * (this.onT / 0.5));
    const outline = conf < 20 || ds === 'TURN' || ds === 'LOST';
    const alpha = outline ? 0.35 : 0.4 + 0.5 * (conf / 100);
    const style = {
      body: this.col.body,
      rim: this.col.rim,
      alpha: alpha * this.arrowA,
      rimAlpha: (outline ? 1 : 0.55 + 0.45 * (conf / 100)) * this.arrowA * (ds === 'LOST' ? 0.7 : 1),
      glow: this.arrowA * (this.onT >= 0 && this.onT < 0.5 ? 2 : 1),
      outline,
      dash: ds === 'LOST',
    };
    if (cfg.arrow === 'Flat') {
      const psi = this.rel.az;
      drawFlatArrow(ctx, psi, 960, 330, 150 * pulse, style);
      this.box('arrow', 700, 150, 520, 360, true);
      return;
    }
    if (f.fix.ambiguous && f.fix.alt && !outline) {
      const b2 = arrowBasis(f.R, f.fix.alt);
      const p2 = projectArrow(b2, cfg.arrowSize * 0.8, bob);
      drawArrow(ctx, p2, { body: STYLE_GREY.body, rim: STYLE_GREY.rim, alpha: 0.3, outline: true, dash: true, rimAlpha: 0.7 });
    }
    const basis = arrowBasis(f.R, us);
    const pr = projectArrow(basis, cfg.arrowSize * pulse, bob);
    drawArrow(ctx, pr, style);
    this.arrowProj = pr;
    this.box('arrow', pr.bbox.x, pr.bbox.y, pr.bbox.w, pr.bbox.h, true);
    const el = azElFromDir(this.us)[1];
    if (Math.abs(el) > 30 && (ds === 'FIX' || ds === 'STALE' || ds === 'NEAR' || ds === 'BEHIND')) {
      const up = el > 0;
      const col = rgb(this.col.rim, 0.95);
      const x = 1256, y = 330;
      icon(ctx, up ? 'chevUp' : 'chevDown', x, y - 40 + (up ? 0 : 6), 44, col, 2.6);
      icon(ctx, up ? 'chevUp' : 'chevDown', x, y - 18 + (up ? 0 : 6), 44, rgb(this.col.rim, 0.55), 2.6);
      this.txt(ctx, String(Math.round(Math.abs(el))), x + 54, y + 6, 40, col, 'left', 700, 'L:elhint');
    }
  }

  drawEdgeChevrons(ctx) {
    const right = this.rel.az > 0;
    const T = this.T;
    for (let i = 0; i < 3; i++) {
      const a = 0.25 + 0.75 * Math.max(0, Math.sin(T * 6 - i * 0.9));
      const x = right ? 1696 + i * 18 : 224 - i * 18;
      icon(ctx, right ? 'chevRight' : 'chevLeft', x - 28, 540 - 28, 56, rgb(COL.amber, a), 2.8);
    }
    this.box('L:edgechev', right ? 1668 : 160, 512, 92, 56);
  }

  drawMapBlock(ctx) {
    const f = this.frame;
    const k = MAP_SCALE[this.cfg.mapSize] || 1;
    const R = 140 * k;
    const cx = 1740 - R, cy = 970 - R;
    const ds = this.ds;
    const showHeat = ['FIX', 'BEHIND', 'NEAR', 'STALE', 'LOST'].includes(ds);
    const lost = ds === 'LOST';
    const tauFade = this.cfg.peakHold > 0 ? this.cfg.peakHold : 30;
    const conf = lost ? this.lastConf : f.fix.conf;
    const rot = this.cfg.minimap === 'north' ? this.zero : f.head.yaw;
    const harm = firstHarmonic(this.ringH);
    const marker = showHeat && !this.screenOnly ? {
      az: azElFromDir(this.us)[0],
      d: f.dist.m,
      f: f.dist.f,
      color: lost ? COL.grey : this.onTarget ? COL.green : ds === 'BEHIND' ? COL.amber : COL.cyan,
      alpha: lost ? 0.5 : 1,
    } : null;
    const m = {
      k, cx, cy,
      mode: this.cfg.minimap,
      rot,
      headPsi: f.head.yaw - rot,
      T: this.T,
      H: this.heatH,
      ringH: this.ringH,
      ringAlpha: ds === 'SEARCH' ? 0.2 : 0.95,
      showHeat,
      aConf: 0.3 + 0.65 * (conf / 100),
      desat: lost ? clamp(this.lostT / tauFade) : 0,
      range: MAP_RANGE[this.cfg.mapRange] || AUTO_RANGE,
      harm: ds === 'SEARCH' ? null : harm,
      marker,
      peak: this.peak,
      search: ds === 'SEARCH',
      labels: true,
    };
    drawMap(ctx, m);
    this.box('L:map', cx - R, cy - R, 2 * R, 2 * R);
  }

  drawChannelChip(ctx) {
    const meta = this.meta;
    plate(ctx, 176, 106, 420, 56);
    const ch = raceChannel(meta.freq_mhz);
    let x = 196;
    if (ch) x += this.txt(ctx, ch, x, 135, 34, rgb(COL.cyan), 'left', 700, 'chip:ch') + 14;
    x += this.txt(ctx, String(meta.freq_mhz), x, 135, 34, COL.text, 'left', 700, 'chip:freq') + 16;
    ctx.fillStyle = 'rgba(127,155,176,0.5)';
    ctx.fillRect(x, 120, 2, 30);
    x += 16;
    this.txt(ctx, String(meta.bw_mhz), x, 135, 30, COL.dim, 'left', 600, 'chip:bw');
    const bursts = meta.signal === 'bursts';
    icon(ctx, bursts ? 'bursts' : 'steady', 176 + 420 - (bursts ? 130 : 64), 114, 40, rgb(COL.cyan, 0.9), 2);
    if (bursts) this.txt(ctx, String(Math.round((meta.duty ?? 0.4) * 100)), 176 + 420 - 20, 135, 28, COL.dim, 'right', 600, 'chip:duty');
    this.box('L:chan', 176, 106, 420, 56);
  }

  drawChips(ctx) {
    const f = this.frame;
    this.drawChannelChip(ctx);
    plate(ctx, 1344, 106, 400, 56);
    const sc = this.stateColor();
    const iconName = { SEARCH: 'search', TURN: 'turn', FIX: 'fix', BEHIND: 'behind', NEAR: 'near', LOST: 'lost', NOCAL: 'nocal', STALE: 'stale' }[this.stale ? 'STALE' : this.ds];
    const stCol = this.stale ? COL.amber : sc;
    icon(ctx, iconName, 1358, 114, 40, rgb(stCol), 2.2);
    const conf = this.ds === 'LOST' ? this.lastConf : f.fix.conf;
    const pipsOn = ['SEARCH', 'NOCAL'].includes(this.ds) ? 0 : Math.ceil(conf / 20 - 0.0001);
    for (let i = 0; i < 5; i++) {
      const hh = 12 + i * 5;
      const px = 1416 + i * 28;
      roundRect(ctx, px, 142 - hh, 20, hh, 4);
      ctx.fillStyle = i < pipsOn ? rgb(stCol, 0.95) : 'rgba(127,155,176,0.25)';
      ctx.fill();
    }
    const sig = ['SEARCH', 'NOCAL'].includes(this.ds) ? '--' : '\u00b1' + Math.round(f.fix.sigma);
    this.txt(ctx, sig, 1344 + 400 - 18, 135, 34, this.ds === 'LOST' ? COL.dim : COL.text, 'right', 700, 'chip:sigma');
    this.box('L:state', 1344, 106, 400, 56);
  }

  drawMessage(ctx) {
    const ds = this.ds;
    let ic = null, s = null, col = COL.cyan;
    if (ds === 'SEARCH') { ic = 'search'; s = 'No signal'; col = [140, 180, 205]; }
    else if (ds === 'TURN') { ic = 'turn'; s = 'Turn head'; col = COL.cyan; }
    else if (ds === 'BEHIND') { ic = 'behind'; s = 'Behind'; col = COL.amber; }
    else if (ds === 'NEAR') { ic = 'near'; s = 'Very near'; col = COL.cyan; }
    else if (ds === 'LOST') { ic = 'lost'; s = 'Lost'; col = COL.grey; }
    else if (ds === 'NOCAL') { ic = 'nocal'; s = 'Calibrate'; col = COL.amber; }
    else if (ds === 'STALE') { ic = 'stale'; s = 'Check cal'; col = COL.amber; }
    if (!ic) return;
    ctx.font = font(36, 700);
    let tw = ctx.measureText(s).width;
    let extra = 0, timer = null;
    if (ds === 'LOST') {
      const sec = Math.floor(this.lostT);
      timer = Math.floor(sec / 60) + ':' + String(sec % 60).padStart(2, '0');
      extra = ctx.measureText(timer).width + 28;
    }
    const total = 48 + 14 + tw + extra;
    const x0 = 960 - total / 2;
    icon(ctx, ic, x0, 600 - 24, 48, rgb(col), 2.2);
    this.txt(ctx, s, x0 + 62, 601, 36, rgb(col), 'left', 700, 'L:msg');
    if (timer) this.txt(ctx, timer, x0 + 62 + tw + 28, 601, 36, COL.text, 'left', 700, 'L:msgtimer');
  }

  drawDistance(ctx) {
    const f = this.frame;
    const ds = this.ds;
    const units = this.cfg.units;
    const known = ['FIX', 'BEHIND', 'NEAR', 'STALE', 'LOST'].includes(ds) && f.dist.m;
    const dim = ds === 'LOST';
    const cy = 800;
    if (!known) {
      if (ds === 'SEARCH') return;
      this.txt(ctx, '--', 960, cy, 72, 'rgba(127,155,176,0.5)', 'center', 700, 'L:dist');
      return;
    }
    const honest = f.dist.f <= 3;
    const col = dim ? 'rgba(160,172,188,0.8)' : COL.text;
    if (!honest) {
      this.txt(ctx, BAND_WORD[f.dist.band], 960, cy, 64, col, 'center', 700, 'L:dist');
      this.drawTrend(ctx, 960 + 150, cy);
      return;
    }
    const L = fmtLen(f.dist.m, units);
    ctx.font = font(72, 700);
    const tw = ctx.measureText('~' + L.n).width;
    ctx.font = font(40, 600);
    const uw = ctx.measureText(L.u).width;
    const total = tw + 12 + uw;
    const x0 = 960 - total / 2;
    this.txt(ctx, '~' + L.n, x0, cy, 72, col, 'left', 700, 'L:dist');
    this.txt(ctx, L.u, x0 + tw + 12, cy + 12, 40, COL.dim, 'left', 600, 'L:distunit');
    const lo = fmtLen(f.dist.m / f.dist.f, units), hi = fmtLen(f.dist.m * f.dist.f, units);
    const mixed = lo.u !== hi.u;
    this.txt(ctx, (mixed ? lo.n + ' ' + lo.u : lo.n) + ' to ' + (mixed ? hi.n + ' ' + hi.u : hi.n), 960, cy + 58, 30, COL.dim, 'center', 600, 'L:distint');
    this.drawTrend(ctx, x0 + total + 44, cy);
  }

  drawTrend(ctx, x, y) {
    const t = this.frame.dist.trend;
    if (!t || this.ds === 'LOST') return;
    const closing = t < 0;
    const n = Math.abs(t);
    const col = closing ? COL.green : COL.amber;
    for (let i = 0; i < n; i++) {
      icon(ctx, closing ? 'chevUp' : 'chevDown', x, y - 26 + i * (closing ? -16 : 16) + (closing ? 8 : -8), 48, rgb(col, 0.95 - i * 0.2), 3);
    }
    this.box('L:trend', x, y - 30, 48, 60);
  }

  drawLevelBar(ctx) {
    const f = this.frame, meta = this.meta;
    const [lo, hi] = meta.range_db;
    const x = 660, y = 900, w = 600, h = 24;
    roundRect(ctx, x, y, w, h, 12);
    ctx.fillStyle = 'rgba(6,14,26,0.74)';
    ctx.fill();
    ctx.strokeStyle = COL.plateEdge;
    ctx.lineWidth = 2;
    ctx.stroke();
    const v = clamp((f.level - lo) / (hi - lo));
    const wv = Math.max(0, v * (w - 8));
    if (wv > 1) {
      const g = ctx.createLinearGradient(x + 4, 0, x + 4 + (w - 8), 0);
      for (let i = 0; i <= 8; i++) {
        const c = ramp(i / 8);
        g.addColorStop(i / 8, rgb(c));
      }
      ctx.save();
      roundRect(ctx, x + 4, y + 4, wv, h - 8, 8);
      ctx.clip();
      ctx.fillStyle = g;
      ctx.fillRect(x + 4, y + 4, w - 8, h - 8);
      ctx.restore();
    }
    const pv = clamp((f.peak - lo) / (hi - lo));
    ctx.fillStyle = 'rgba(255,255,255,0.95)';
    ctx.fillRect(x + 4 + pv * (w - 8) - 2, y + 1, 4, h - 2);
    if (f.clip.some(Boolean)) {
      roundRect(ctx, x + w - 22, y + 4, 18, h - 8, 5);
      ctx.fillStyle = rgb(COL.red, 0.95);
      ctx.fill();
    }
    ctx.fillStyle = 'rgba(127,155,176,0.7)';
    ctx.fillRect(x + 4, y + 2, 2, h - 4);
    this.box('L:level', x, y, w, h);
  }

  drawLadder(ctx) {
    const f = this.frame;
    const x = 1436, y = 710, w = 12, h = 240;
    const cy = y + h / 2;
    const scale = (h / 2) / 45;
    roundRect(ctx, x, y, w, h, 6);
    ctx.fillStyle = 'rgba(6,14,26,0.74)';
    ctx.fill();
    ctx.strokeStyle = COL.plateEdge;
    ctx.lineWidth = 2;
    ctx.stroke();
    ctx.strokeStyle = 'rgba(160,200,225,0.7)';
    ctx.lineWidth = 3;
    for (const e of [-30, 0, 30]) {
      const ty = cy - e * scale;
      ctx.beginPath(); ctx.moveTo(x + w + 2, ty); ctx.lineTo(x + w + (e === 0 ? 12 : 7), ty); ctx.stroke();
    }
    const p = f.head.pitch;
    const a = clamp(p + 11.2, -45, 45), b = clamp(p - 11.2, -45, 45);
    ctx.fillStyle = 'rgba(150,230,255,0.22)';
    ctx.fillRect(x + 2, cy - a * scale, w - 4, (a - b) * scale);
    const ds = this.ds;
    const has = ['FIX', 'BEHIND', 'NEAR', 'STALE', 'LOST'].includes(ds);
    if (has) {
      const el = azElFromDir(this.us)[1];
      const ey = cy - clamp(el, -45, 45) * scale;
      const col = ds === 'LOST' ? COL.grey : this.onTarget ? COL.green : ds === 'BEHIND' ? COL.amber : COL.cyan;
      ctx.beginPath();
      ctx.moveTo(x - 4, ey);
      ctx.lineTo(x - 24, ey - 13);
      ctx.lineTo(x - 24, ey + 13);
      ctx.closePath();
      ctx.fillStyle = rgb(col);
      ctx.fill();
      ctx.fillRect(x, ey - 2, w, 4);
      const s = (el > 0.5 ? '+' : el < -0.5 ? '-' : '') + Math.round(Math.abs(el));
      this.txt(ctx, s, x - 32, ey, 28, rgb(col), 'right', 700, 'L:elnum');
    }
    this.box('L:ladder', x - 90, y - 20, 90 + w + 10, h + 40);
  }

  drawBars(ctx) {
    const f = this.frame, meta = this.meta;
    const [lo, hi] = meta.range_db;
    const y0 = 716, hh = 180;
    let best = 0;
    for (let i = 1; i < 4; i++) if (f.ant[i] > f.ant[best]) best = i;
    for (let i = 0; i < 4; i++) {
      const x = 184 + i * 36;
      roundRect(ctx, x, y0, 22, hh, 7);
      ctx.fillStyle = 'rgba(6,14,26,0.74)';
      ctx.fill();
      ctx.strokeStyle = f.suspect[i] ? rgb(COL.amber, 0.95) : COL.plateEdge;
      ctx.lineWidth = f.suspect[i] ? 3 : 2;
      ctx.stroke();
      const v = clamp((f.ant[i] - lo) / (hi - lo));
      const bh = v * (hh - 8);
      if (bh > 1) {
        ctx.save();
        roundRect(ctx, x + 3, y0 + 4, 16, hh - 8, 5);
        ctx.clip();
        ctx.globalAlpha = i === best ? 1 : 0.7;
        ctx.fillStyle = COL.ant[i];
        ctx.fillRect(x + 3, y0 + hh - 4 - bh, 16, bh);
        ctx.restore();
      }
      if (f.clip[i]) {
        roundRect(ctx, x + 3, y0 + 4, 16, 9, 3);
        ctx.fillStyle = rgb(COL.red);
        ctx.fill();
      }
      if (f.suspect[i]) {
        ctx.beginPath();
        ctx.moveTo(x + 11, y0 - 22); ctx.lineTo(x + 20, y0 - 5); ctx.lineTo(x + 2, y0 - 5);
        ctx.closePath();
        ctx.fillStyle = rgb(COL.amber);
        ctx.fill();
        ctx.fillStyle = 'rgba(3,8,14,0.95)';
        ctx.fillRect(x + 10, y0 - 17, 2, 6);
        ctx.fillRect(x + 10, y0 - 9, 2, 2);
      }
      this.txt(ctx, String(i + 1), x + 11, 918, 28, COL.ant[i], 'center', 700, 'L:antnum' + i);
    }
    this.box('L:bars', 184, 694, 130, 238);
  }

  drawHeadIcon(ctx, cx = 388, cy = 806, k = 1) {
    const f = this.frame, meta = this.meta;
    let best = 0;
    for (let i = 1; i < 4; i++) if (f.ant[i] > f.ant[best]) best = i;
    const [lo, hi] = meta.range_db;
    const on = ['SEARCH'].includes(this.ds) ? false : true;
    for (let i = 0; i < 4; i++) {
      const a = (meta.ant_az[i] - 90) * DEG;
      const lit = on && i === best;
      const v = clamp((f.ant[i] - lo) / (hi - lo));
      const r0 = 26 * k, r1 = (34 + 12 * v) * k, span = 25 * DEG;
      ctx.save();
      ctx.beginPath();
      ctx.arc(cx, cy, r1, a - span, a + span);
      ctx.arc(cx, cy, r0, a + span, a - span, true);
      ctx.closePath();
      ctx.globalAlpha = lit ? 1 : 0.4;
      ctx.fillStyle = COL.ant[i];
      if (lit) { ctx.shadowColor = COL.ant[i]; ctx.shadowBlur = 16; }
      ctx.fill();
      ctx.restore();
    }
    ctx.beginPath(); ctx.arc(cx, cy, 19 * k, 0, Math.PI * 2);
    ctx.fillStyle = 'rgba(8,16,28,0.95)'; ctx.fill();
    ctx.lineWidth = 3; ctx.strokeStyle = 'rgba(200,230,250,0.9)'; ctx.stroke();
    ctx.beginPath(); ctx.moveTo(cx, cy - 19 * k); ctx.lineTo(cx, cy - 25 * k);
    ctx.lineWidth = 4; ctx.lineCap = 'round'; ctx.strokeStyle = 'rgba(235,248,255,0.95)'; ctx.stroke();
    if (k === 1) this.box('L:head', cx - 48, cy - 48, 96, 96);
  }

  drawGainText(ctx) {
    const f = this.frame;
    const g = Math.round(f.gain);
    let x = 184;
    x += this.txt(ctx, 'G', x, 966, 28, COL.dim, 'left', 600, 'L:gain') + 10;
    x += this.txt(ctx, String(g), x, 966, 28, COL.text, 'left', 700, 'L:gainv') + 26;
    const unit = this.cfg.level === 'dBm' ? 'dBm' : 'dB';
    x += this.txt(ctx, String(Math.round(f.level)), x, 966, 28, COL.text, 'left', 700, 'L:lvl') + 8;
    this.txt(ctx, unit, x, 966, 28, COL.dim, 'left', 600, 'L:lvlu');
  }

  drawStrip(ctx) {
    const f = this.frame, meta = this.meta;
    const x = 560, y = 950, w = 780, h = 40;
    plate(ctx, x, y, w, h, 10);
    const sp = f.spectrum || this.stripData || (this.stripData = makeStrip());
    const n = sp.length;
    for (let i = 0; i < n; i++) {
      const v = sp[i];
      const bh = v * (h - 10);
      ctx.fillStyle = 'rgba(80,200,240,0.65)';
      ctx.fillRect(x + 6 + (i * (w - 12)) / n, y + h - 5 - bh, Math.max(1, (w - 12) / n - 1), bh);
    }
    const cxp = x + 6 + ((meta.freq_mhz - 5100) / 800) * (w - 12);
    ctx.fillStyle = rgb(COL.amber);
    ctx.fillRect(cxp - 2, y + 2, 4, h - 4);
    this.box('L:strip', x, y, w, h);
  }
}

function makeStrip() {
  const n = 160, out = new Array(n).fill(0.08);
  const add = (c, a, wd) => {
    for (let i = 0; i < n; i++) out[i] = Math.max(out[i], a * Math.exp(-0.5 * Math.pow((i - c) / wd, 2)));
  };
  add((5806 - 5100) / 5, 0.95, 1.2);
  add((5732 - 5100) / 5, 0.5, 1);
  add((5865 - 5100) / 5, 0.62, 3);
  add((5658 - 5100) / 5, 0.3, 1);
  for (let i = 0; i < n; i++) out[i] += 0.05 * Math.abs(Math.sin(i * 12.9898) * 43758.5453 % 1);
  return out;
}
