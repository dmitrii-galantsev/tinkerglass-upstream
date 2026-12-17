export const W = 1920;
export const H = 1080;
export const SAFE = { x: 160, y: 90, w: 1600, h: 900 };
export const F = 2726;
export const CAM = { f: 1080, tilt: 25, z0: 6, cx: 960, cy: 330 };

export const FONT = '"Bahnschrift","Roboto Condensed","DejaVu Sans Condensed","Liberation Sans Narrow","Arial Narrow",Arial,sans-serif';
export const font = (px, w = 600) => `${w} ${px}px ${FONT}`;

export const COL = {
  ink: [3, 6, 11],
  plate: 'rgba(6,14,26,0.74)',
  plateEdge: 'rgba(80,215,255,0.30)',
  text: '#e8f6ff',
  dim: '#7f9bb0',
  faint: 'rgba(127,155,176,0.45)',
  cyan: [52, 229, 255],
  blue: [42, 107, 255],
  amber: [255, 163, 26],
  green: [53, 255, 147],
  red: [255, 64, 86],
  grey: [140, 152, 168],
  white: [255, 255, 255],
  ant: ['#ff5fd2', '#d6ff4a', '#2fe6c8', '#8f7dff'],
};

export const rgb = (c, a = 1) => `rgba(${c[0] | 0},${c[1] | 0},${c[2] | 0},${a})`;
export const mix = (a, b, t) => [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t];
export const shade = (c, k) => [Math.min(255, c[0] * k), Math.min(255, c[1] * k), Math.min(255, c[2] * k)];

const RAMP = [
  [0.0, 5, 10, 44],
  [0.25, 10, 58, 176],
  [0.5, 22, 224, 255],
  [0.78, 255, 225, 72],
  [1.0, 255, 255, 255],
];
export function ramp(v, out = [0, 0, 0]) {
  v = v < 0 ? 0 : v > 1 ? 1 : v;
  let i = 1;
  while (i < RAMP.length - 1 && v > RAMP[i][0]) i++;
  const a = RAMP[i - 1], b = RAMP[i];
  const t = (v - a[0]) / (b[0] - a[0]);
  out[0] = a[1] + (b[1] - a[1]) * t;
  out[1] = a[2] + (b[2] - a[2]) * t;
  out[2] = a[3] + (b[3] - a[3]) * t;
  return out;
}

export function roundRect(ctx, x, y, w, h, r) {
  ctx.beginPath();
  ctx.moveTo(x + r, y);
  ctx.arcTo(x + w, y, x + w, y + h, r);
  ctx.arcTo(x + w, y + h, x, y + h, r);
  ctx.arcTo(x, y + h, x, y, r);
  ctx.arcTo(x, y, x + w, y, r);
  ctx.closePath();
}

export function plate(ctx, x, y, w, h, r = 14, edge = COL.plateEdge) {
  roundRect(ctx, x, y, w, h, r);
  ctx.fillStyle = COL.plate;
  ctx.fill();
  ctx.lineWidth = 2;
  ctx.strokeStyle = edge;
  ctx.stroke();
}
