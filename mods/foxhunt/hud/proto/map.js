import { DEG, clamp, wrap360 } from './math3.js';
import { NB, NR } from './frame.js';
import { COL, rgb, ramp, font } from './theme.js';
import { icon } from './icons.js';

export const AUTO_RANGE = { dmin: 3, dmax: 3000 };
const HEAT_LMIN = Math.log10(3);
const HEAT_SPAN = 3;

export function radiusOf(d, range, k = 1) {
  const t = clamp(Math.log10(d / range.dmin) / Math.log10(range.dmax / range.dmin));
  return k * (20 + 106 * t);
}

let off = null;
let offData = null;
const tmp = [0, 0, 0];

function renderBitmap(m) {
  const k = m.k, R = 140 * k, Rd = R - 10 * k;
  const N = Math.ceil(2 * R + 4);
  if (!off || off.width !== N) {
    off = document.createElement('canvas');
    off.width = off.height = N;
    offData = off.getContext('2d').createImageData(N, N);
  }
  const data = offData.data;
  const rot = m.rot;
  const lrange = Math.log10(m.range.dmax / m.range.dmin);
  const lmin = Math.log10(m.range.dmin);
  const H = m.H, RH = m.ringH;
  const g = m.desat;
  let o = 0;
  for (let py = 0; py < N; py++) {
    const dy = py + 0.5 - N / 2;
    for (let px = 0; px < N; px++, o += 4) {
      const dx = px + 0.5 - N / 2;
      const r = Math.hypot(dx, dy);
      if (r > R + 0.5) { data[o + 3] = 0; continue; }
      const az = wrap360(Math.atan2(dx, -dy) / DEG + rot);
      const bf = az / 5;
      const b0 = Math.floor(bf) % NB, b1 = (b0 + 1) % NB, fb = bf - Math.floor(bf);
      let cr, cg, cb, ca;
      if (r <= Rd) {
        cr = 7; cg = 13; cb = 24; ca = 0.62;
        if (m.showHeat) {
          const s = (r / k - 20) / 106;
          if (s >= 0 && s <= 1) {
            const x = lmin + s * lrange;
            const jf = ((x - HEAT_LMIN) / HEAT_SPAN) * NR - 0.5;
            if (jf > -1 && jf < NR) {
              const j0 = Math.floor(jf), fj = jf - j0;
              const j0c = Math.max(0, j0), j1c = Math.min(NR - 1, j0 + 1);
              const w0 = 1 - fj, w1 = fj;
              const hv = ((H[b0 * NR + j0c] * w0 + H[b0 * NR + j1c] * w1) * (1 - fb) + (H[b1 * NR + j0c] * w0 + H[b1 * NR + j1c] * w1) * fb);
              if (hv > 0.02) {
                ramp(hv, tmp);
                let a = Math.min(1, hv * 1.5) * m.aConf;
                let tr = tmp[0], tg = tmp[1], tb = tmp[2];
                if (g > 0) {
                  const l = 0.3 * tr + 0.59 * tg + 0.11 * tb;
                  tr += (l * 0.8 - tr) * g; tg += (l * 0.85 - tg) * g; tb += (l * 0.9 - tb) * g;
                  a *= 1 - 0.55 * g;
                }
                const ao = a + ca * (1 - a);
                cr = (tr * a + cr * ca * (1 - a)) / ao;
                cg = (tg * a + cg * ca * (1 - a)) / ao;
                cb = (tb * a + cb * ca * (1 - a)) / ao;
                ca = ao;
              }
            }
          }
        }
        if (r > Rd - 1.5 * k) ca *= 0.5;
      } else if (r > Rd + 2 * k) {
        const v0 = RH[b0], v1 = RH[b1];
        let v = NaN;
        if (Number.isFinite(v0) && Number.isFinite(v1)) v = v0 * (1 - fb) + v1 * fb;
        else if (Number.isFinite(v0) && fb < 0.5) v = v0;
        else if (Number.isFinite(v1) && fb >= 0.5) v = v1;
        if (Number.isFinite(v)) {
          ramp(0.08 + 0.92 * v, tmp);
          cr = tmp[0]; cg = tmp[1]; cb = tmp[2]; ca = m.ringAlpha;
          if (g > 0) { const l = 0.3 * cr + 0.59 * cg + 0.11 * cb; cr += (l * 0.8 - cr) * g; cg += (l * 0.85 - cg) * g; cb += (l * 0.9 - cb) * g; ca *= 1 - 0.5 * g; }
        } else {
          cr = 70; cg = 84; cb = 102; ca = 0.28;
        }
      } else {
        cr = 0; cg = 0; cb = 0; ca = 0.0;
      }
      if (r > R - 0.5) ca *= clamp(R + 0.5 - r);
      data[o] = cr; data[o + 1] = cg; data[o + 2] = cb; data[o + 3] = ca * 255;
    }
  }
  off.getContext('2d').putImageData(offData, 0, 0);
  return off;
}

const psiToCanvas = (psiDeg) => (psiDeg - 90) * DEG;

export function drawMap(ctx, m) {
  const k = m.k, R = 140 * k, Rd = R - 10 * k;
  const cx = m.cx, cy = m.cy;
  const rot = m.rot;
  const psi = (azWorld) => azWorld - rot;

  const bmp = renderBitmap(m);
  ctx.drawImage(bmp, cx - bmp.width / 2, cy - bmp.height / 2);

  ctx.lineWidth = 2;
  ctx.strokeStyle = 'rgba(150,215,255,0.55)';
  ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.stroke();
  ctx.strokeStyle = 'rgba(150,215,255,0.25)';
  ctx.beginPath(); ctx.arc(cx, cy, Rd, 0, Math.PI * 2); ctx.stroke();

  const rings = [[10, '10'], [100, '100'], [1000, '1k']];
  ctx.save();
  ctx.beginPath(); ctx.arc(cx, cy, Rd - 1, 0, Math.PI * 2); ctx.clip();
  for (const [d, lab] of rings) {
    if (d < m.range.dmin * 1.05 || d > m.range.dmax * 0.95) continue;
    const r = radiusOf(d, m.range, k);
    ctx.lineWidth = d === 100 ? 2 : 1.5;
    ctx.strokeStyle = d === 100 ? 'rgba(170,225,255,0.34)' : 'rgba(170,225,255,0.2)';
    ctx.beginPath(); ctx.arc(cx, cy, r, 0, Math.PI * 2); ctx.stroke();
  }
  ctx.restore();
  if (m.labels) {
    ctx.font = font(28, 600);
    ctx.textBaseline = 'middle';
    ctx.textAlign = 'center';
    for (const [d, lab] of rings) {
      if (d < m.range.dmin * 1.05 || d > m.range.dmax * 0.95) continue;
      const r = radiusOf(d, m.range, k);
      const a = 160 * DEG;
      const x = cx + Math.sin(a) * r, y = cy - Math.cos(a) * r;
      ctx.lineWidth = 6;
      ctx.strokeStyle = 'rgba(3,8,14,0.85)';
      ctx.strokeText(lab, x, y);
      ctx.fillStyle = 'rgba(205,235,255,0.72)';
      ctx.fillText(lab, x, y);
    }
  }

  const headPsi = m.headPsi;
  ctx.save();
  ctx.beginPath(); ctx.arc(cx, cy, Rd - 1, 0, Math.PI * 2); ctx.clip();
  const wg = ctx.createRadialGradient(cx, cy, 0, cx, cy, Rd);
  wg.addColorStop(0, 'rgba(150,235,255,0.30)');
  wg.addColorStop(1, 'rgba(150,235,255,0.06)');
  ctx.fillStyle = wg;
  ctx.beginPath();
  ctx.moveTo(cx, cy);
  ctx.arc(cx, cy, Rd, psiToCanvas(headPsi - 22), psiToCanvas(headPsi + 22));
  ctx.closePath();
  ctx.fill();
  ctx.lineWidth = 1.5;
  ctx.strokeStyle = 'rgba(190,245,255,0.45)';
  ctx.stroke();
  ctx.restore();

  ctx.save();
  ctx.translate(cx, cy);
  ctx.rotate(headPsi * DEG);
  ctx.beginPath();
  ctx.moveTo(0, -11 * k); ctx.lineTo(8 * k, 8 * k); ctx.lineTo(0, 4 * k); ctx.lineTo(-8 * k, 8 * k); ctx.closePath();
  ctx.fillStyle = rgb(COL.green, 0.95);
  ctx.fill();
  ctx.lineWidth = 2;
  ctx.strokeStyle = 'rgba(3,10,8,0.8)';
  ctx.stroke();
  ctx.restore();

  if (m.mode !== 'north') {
    drawRimTick(ctx, cx, cy, Rd + 5 * k, psi(0), 'hollow', [235, 245, 255], k);
  }
  if (m.harm !== null && m.harm !== undefined) {
    drawRimTick(ctx, cx, cy, Rd + 5 * k, psi(m.harm), 'solid', COL.amber, k);
  }

  if (m.peak && m.showHeat) {
    const az = m.peak.b * 5;
    const x = ((m.peak.j + 0.5) / NR) * HEAT_SPAN + HEAT_LMIN;
    const r = radiusOf(Math.pow(10, x), m.range, k);
    const a = psiToCanvas(psi(az));
    const px = cx + Math.cos(a) * r, py = cy + Math.sin(a) * r;
    if (r < Rd) {
      ctx.fillStyle = 'rgba(255,255,255,0.95)';
      ctx.beginPath(); ctx.arc(px, py, 4.5 * k, 0, Math.PI * 2); ctx.fill();
    }
  }

  if (m.marker) {
    const mk = m.marker;
    const honest = mk.d && mk.f <= 3;
    const r = honest ? Math.min(Rd - 12 * k, radiusOf(mk.d, m.range, k)) : Rd - 3 * k;
    const a = psiToCanvas(psi(mk.az));
    const px = cx + Math.cos(a) * r, py = cy + Math.sin(a) * r;
    const col = mk.color;
    const pulse = 0.5 + 0.5 * Math.sin(m.T * 4);
    ctx.lineWidth = 3 * k;
    ctx.strokeStyle = rgb(col, mk.alpha * (0.5 + 0.5 * pulse));
    ctx.beginPath(); ctx.arc(px, py, (13 + 3 * pulse) * k, 0, Math.PI * 2); ctx.stroke();
    ctx.fillStyle = rgb(mix2(col, [20, 70, 220], 0.35), mk.alpha);
    ctx.beginPath(); ctx.arc(px, py, 8 * k, 0, Math.PI * 2); ctx.fill();
    ctx.lineWidth = 2.5 * k;
    ctx.strokeStyle = rgb([255, 255, 255], mk.alpha * 0.9);
    ctx.stroke();
  }

  if (m.search) drawSearch(ctx, m);
}

const mix2 = (a, b, t) => [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t];

function drawRimTick(ctx, cx, cy, r, psiDeg, kind, col, k) {
  ctx.save();
  ctx.translate(cx, cy);
  ctx.rotate(psiDeg * DEG);
  ctx.beginPath();
  ctx.moveTo(0, -r - 5 * k);
  ctx.lineTo(7 * k, -r + 7 * k);
  ctx.lineTo(-7 * k, -r + 7 * k);
  ctx.closePath();
  ctx.lineWidth = 2.5 * k;
  ctx.strokeStyle = 'rgba(3,8,14,0.9)';
  ctx.stroke();
  if (kind === 'solid') {
    ctx.fillStyle = rgb(col, 1);
    ctx.fill();
  } else {
    ctx.strokeStyle = rgb(col, 0.95);
    ctx.lineWidth = 2 * k;
    ctx.stroke();
  }
  ctx.restore();
}

function drawSearch(ctx, m) {
  const k = m.k, R = 140 * k, Rd = R - 10 * k;
  const { cx, cy, T } = m;
  ctx.save();
  ctx.beginPath(); ctx.arc(cx, cy, Rd - 1, 0, Math.PI * 2); ctx.clip();
  const a0 = (T * 1.6) % (Math.PI * 2);
  const steps = 18;
  for (let i = 0; i < steps; i++) {
    const a1 = a0 - (i * 0.9 * Math.PI) / (steps * 2);
    const a2 = a0 - ((i + 1) * 0.9 * Math.PI) / (steps * 2);
    ctx.beginPath();
    ctx.moveTo(cx, cy);
    ctx.arc(cx, cy, Rd, a2, a1);
    ctx.closePath();
    ctx.fillStyle = `rgba(80,210,255,${0.2 * (1 - i / steps)})`;
    ctx.fill();
  }
  ctx.lineWidth = 2;
  ctx.strokeStyle = 'rgba(140,235,255,0.75)';
  ctx.beginPath(); ctx.moveTo(cx, cy); ctx.lineTo(cx + Math.cos(a0) * Rd, cy + Math.sin(a0) * Rd); ctx.stroke();
  ctx.restore();
  const s = 56 * k;
  ctx.fillStyle = 'rgba(5,12,22,0.7)';
  ctx.beginPath(); ctx.arc(cx, cy, s * 0.72, 0, Math.PI * 2); ctx.fill();
  icon(ctx, 'search', cx - s / 2, cy - s / 2, s, 'rgba(150,215,240,0.95)', 1.8);
}
