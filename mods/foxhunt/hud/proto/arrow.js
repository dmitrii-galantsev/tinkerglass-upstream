import { DEG, clamp, cross, dot, len, norm, mulRtV, smooth } from './math3.js';
import { CAM, rgb, shade, mix, COL } from './theme.js';

export const OUTLINE = [
  [1, 0], [-0.1, 0.8], [0.1, 0.3], [-1, 0.3], [-1, -0.3], [0.1, -0.3], [-0.1, -0.8],
];
export const THICK = 0.12;
const CAP_TRIS = [[0, 1, 2], [0, 2, 5], [0, 5, 6], [2, 3, 4], [2, 4, 5]];
export const LIGHT = norm([-0.5, -0.6, -0.62]);

function buildMesh() {
  const n = OUTLINE.length;
  const verts = [];
  for (const z of [THICK, -THICK]) for (const [x, y] of OUTLINE) verts.push([x, y, z]);
  let area = 0;
  for (let i = 0; i < n; i++) {
    const a = OUTLINE[i], b = OUTLINE[(i + 1) % n];
    area += a[0] * b[1] - b[0] * a[1];
  }
  const tris = [];
  for (const t of CAP_TRIS) tris.push({ i: t.slice(), n: [0, 0, 1], face: 0 });
  for (const t of CAP_TRIS) tris.push({ i: t.map((k) => k + n), n: [0, 0, -1], face: 1 });
  const faces = [
    { v: OUTLINE.map((_, i) => i), n: [0, 0, 1], tris: CAP_TRIS.map((t) => t.slice()) },
    { v: OUTLINE.map((_, i) => i + n), n: [0, 0, -1], tris: CAP_TRIS.map((t) => t.map((k) => k + n)) },
  ];
  for (let i = 0; i < n; i++) {
    const j = (i + 1) % n;
    const dx = OUTLINE[j][0] - OUTLINE[i][0], dy = OUTLINE[j][1] - OUTLINE[i][1];
    const l = Math.hypot(dx, dy);
    const nn = area > 0 ? [dy / l, -dx / l, 0] : [-dy / l, dx / l, 0];
    const q = [i, j, j + n, i + n];
    tris.push({ i: [q[0], q[1], q[2]], n: nn, face: 2 + i });
    tris.push({ i: [q[0], q[2], q[3]], n: nn, face: 2 + i });
    faces.push({ v: q, n: nn, tris: [[q[0], q[1], q[2]], [q[0], q[2], q[3]]] });
  }
  return { verts, tris, faces };
}
export const MESH = buildMesh();

export function arrowBasis(R, us) {
  const f = mulRtV(R, us);
  const upW = mulRtV(R, [0, 0, -1]);
  const upH = [0, 0, -1];
  const m = len(cross(f, upW));
  const w = smooth(0.1, 0.3, m);
  const up = norm([upH[0] + (upW[0] - upH[0]) * w, upH[1] + (upW[1] - upH[1]) * w, upH[2] + (upW[2] - upH[2]) * w]);
  let r = cross(f, up);
  if (len(r) < 1e-4) {
    const y = [0, 1, 0];
    const d = dot(y, f);
    r = [y[0] - f[0] * d, y[1] - f[1] * d, y[2] - f[2] * d];
  }
  r = norm(r);
  const t = cross(r, f);
  return { f, r, t };
}

const CT = Math.cos(CAM.tilt * DEG), ST = Math.sin(CAM.tilt * DEG);
function toCam(p) {
  const X = p[1], Y = p[2], Z = p[0];
  return [X, Y * CT - Z * ST, Y * ST + Z * CT];
}

export function projectArrow(basis, size = 1.2, bobPx = 0) {
  const { f, r, t } = basis;
  const V = MESH.verts.map(([ax, ay, az]) => {
    const p = [
      size * (ax * f[0] + ay * r[0] + az * t[0]),
      size * (ax * f[1] + ay * r[1] + az * t[1]),
      size * (ax * f[2] + ay * r[2] + az * t[2]),
    ];
    const c = toCam(p);
    c[2] += CAM.z0;
    return { c, x: CAM.cx + (CAM.f * c[0]) / c[2], y: CAM.cy + (CAM.f * c[1]) / c[2] + bobPx };
  });
  const nrm = (n) => toCam([
    n[0] * f[0] + n[1] * r[0] + n[2] * t[0],
    n[0] * f[1] + n[1] * r[1] + n[2] * t[1],
    n[0] * f[2] + n[1] * r[2] + n[2] * t[2],
  ]);
  const vis = [];
  for (const fc of MESH.faces) {
    const nc = nrm(fc.n);
    let g = [0, 0, 0];
    for (const k of fc.v) { g[0] += V[k].c[0]; g[1] += V[k].c[1]; g[2] += V[k].c[2]; }
    g = g.map((x) => x / fc.v.length);
    if (nc[0] * g[0] + nc[1] * g[1] + nc[2] * g[2] >= 0) continue;
    const lam = Math.max(0, nc[0] * LIGHT[0] + nc[1] * LIGHT[1] + nc[2] * LIGHT[2]);
    vis.push({ v: fc.v, tris: fc.tris, z: g[2], shade: 0.35 + 0.65 * lam });
  }
  vis.sort((p, q) => q.z - p.z);
  let x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9, sx = 0, sy = 0, n = 0;
  for (const tr of vis) for (const k of tr.v) {
    const v = V[k];
    x0 = Math.min(x0, v.x); x1 = Math.max(x1, v.x); y0 = Math.min(y0, v.y); y1 = Math.max(y1, v.y);
    sx += v.x; sy += v.y; n++;
  }
  return { V, vis, bbox: { x: x0, y: y0, w: x1 - x0, h: y1 - y0 }, cx: n ? sx / n : CAM.cx, cy: n ? sy / n : CAM.cy };
}

const layers = {};
function getLayer(id, w, h) {
  let l = layers[id];
  if (!l || l.width !== w || l.height !== h) {
    l = document.createElement('canvas');
    l.width = w;
    l.height = h;
    layers[id] = l;
  }
  return l;
}

function polyPath(p, V, idx) {
  idx.forEach((k, n) => (n ? p.lineTo(V[k].x, V[k].y) : p.moveTo(V[k].x, V[k].y)));
  p.closePath();
}

export function drawArrow(ctx, pr, style) {
  const { V, vis } = pr;
  if (!vis.length) return;
  const { body, rim, alpha } = style;
  const pad = 60;
  const bx = Math.floor(pr.bbox.x - pad), by = Math.floor(pr.bbox.y - pad);
  const bw = Math.ceil(pr.bbox.w + 2 * pad), bh = Math.ceil(pr.bbox.h + 2 * pad);
  const ra = style.rimAlpha ?? 1;

  if (!style.outline) {
    const halo = new Path2D();
    for (const f of vis) polyPath(halo, V, f.v);
    ctx.save();
    ctx.lineJoin = 'round';
    for (const [w, a] of [[60, 0.04], [40, 0.06], [24, 0.09], [12, 0.13]]) {
      ctx.lineWidth = w;
      ctx.strokeStyle = rgb(rim, a * style.glow * ra);
      ctx.stroke(halo);
    }
    ctx.restore();

    const L = getLayer('body', bw, bh);
    const lx = L.getContext('2d');
    lx.clearRect(0, 0, bw, bh);
    lx.save();
    lx.translate(-bx, -by);
    const y0 = pr.bbox.y, y1 = pr.bbox.y + pr.bbox.h;
    for (const f of vis) {
      const c = shade(body, f.shade);
      const g = lx.createLinearGradient(0, y0, 0, y1);
      g.addColorStop(0, rgb(shade(c, 1.2)));
      g.addColorStop(1, rgb(shade(c, 0.8)));
      const p = new Path2D();
      for (const t of f.tris) {
        const a = V[t[0]], b = V[t[1]], d = V[t[2]];
        const area = (b.x - a.x) * (d.y - a.y) - (d.x - a.x) * (b.y - a.y);
        p.moveTo(a.x, a.y);
        if (area >= 0) { p.lineTo(b.x, b.y); p.lineTo(d.x, d.y); } else { p.lineTo(d.x, d.y); p.lineTo(b.x, b.y); }
        p.closePath();
      }
      lx.fillStyle = g;
      lx.strokeStyle = g;
      lx.lineWidth = 1.2;
      lx.fill(p);
      lx.stroke(p);
    }
    lx.restore();
    ctx.globalAlpha = alpha;
    ctx.drawImage(L, bx, by);
    ctx.globalAlpha = 1;
  }

  const R = getLayer('rim', bw, bh);
  const rx = R.getContext('2d');
  rx.clearRect(0, 0, bw, bh);
  rx.save();
  rx.translate(-bx, -by);
  rx.lineCap = 'round';
  rx.lineJoin = 'round';
  if (style.dash) rx.setLineDash([14, 10]);
  const passes = style.outline
    ? [[3.5, 0.95, rim]]
    : [[11, 0.16, rim], [6.5, 0.34, rim], [3.2, 1, mix(rim, COL.white, 0.25)], [1.3, 0.95, COL.white]];
  for (const f of vis) {
    const p = new Path2D();
    polyPath(p, V, f.v);
    rx.save();
    rx.globalCompositeOperation = 'destination-out';
    rx.fillStyle = '#000';
    rx.fill(p);
    rx.restore();
    for (const [w, a, c] of passes) {
      rx.lineWidth = w;
      rx.strokeStyle = rgb(c, a);
      rx.stroke(p);
    }
  }
  rx.restore();
  ctx.globalAlpha = ra;
  ctx.drawImage(R, bx, by);
  ctx.globalAlpha = 1;
}

export function drawFlatArrow(ctx, azDeg, cx, cy, size, style) {
  ctx.save();
  ctx.translate(cx, cy);
  ctx.rotate(azDeg * DEG);
  const s = size;
  const p = new Path2D();
  OUTLINE.forEach(([x, y], i) => {
    const px = y * s, py = -x * s;
    if (i) p.lineTo(px, py); else p.moveTo(px, py);
  });
  p.closePath();
  ctx.fillStyle = rgb(style.body, style.alpha * 0.55);
  if (!style.outline) ctx.fill(p);
  ctx.lineJoin = 'round';
  ctx.lineWidth = 11;
  ctx.strokeStyle = rgb(style.rim, 0.14);
  ctx.stroke(p);
  ctx.lineWidth = 3;
  ctx.strokeStyle = rgb(style.rim, 1);
  if (style.dash) ctx.setLineDash([12, 9]);
  ctx.stroke(p);
  ctx.restore();
}
