const ICONS = {
  search: {
    s: ['M4 8.5 L13.5 18 M4 8.5 A9.5 9.5 0 0 0 13.5 18', 'M9 15.5 L6 21 M4 21 H10', 'M15.5 5 A5 5 0 0 1 19 8.5', 'M15.5 1.5 A8.5 8.5 0 0 1 22.5 8.5'],
    f: [],
  },
  turn: {
    s: ['M12 7.5 A4.5 4.5 0 1 0 12 16.5 A4.5 4.5 0 1 0 12 7.5 Z', 'M12 7.5 V5.5', 'M3.5 7 A10 10 0 0 0 3.5 17', 'M2 14.5 L3.5 17.3 L6.3 15.8', 'M20.5 7 A10 10 0 0 1 20.5 17', 'M22 14.5 L20.5 17.3 L17.7 15.8'],
    f: [],
  },
  fix: {
    s: ['M12 6.5 A5.5 5.5 0 1 0 12 17.5 A5.5 5.5 0 1 0 12 6.5 Z', 'M12 1.5 V6 M12 18 V22.5 M1.5 12 H6 M18 12 H22.5'],
    f: ['M12 10 A2 2 0 1 0 12 14 A2 2 0 1 0 12 10 Z'],
  },
  behind: {
    s: ['M7.5 21 V10.5 A5 5 0 0 1 17.5 10.5 V14.5', 'M13.8 11.8 L17.5 15.8 L21.2 11.8'],
    f: [],
  },
  near: {
    s: ['M12 7 A5 5 0 1 0 12 17 A5 5 0 1 0 12 7 Z', 'M12 2.5 A9.5 9.5 0 1 0 12 21.5 A9.5 9.5 0 1 0 12 2.5 Z'],
    f: ['M12 9.5 A2.5 2.5 0 1 0 12 14.5 A2.5 2.5 0 1 0 12 9.5 Z'],
  },
  lost: {
    s: ['M12 3.5 A8.5 8.5 0 1 0 12 20.5 A8.5 8.5 0 1 0 12 3.5 Z', 'M5.5 18.5 L18.5 5.5'],
    f: [],
  },
  cal: {
    s: ['M12 2.5 A3 3 0 1 0 12 8.5 A3 3 0 1 0 12 2.5 Z', 'M12 15.5 A3 3 0 1 0 12 21.5 A3 3 0 1 0 12 15.5 Z', 'M2.5 12 A3 3 0 1 0 8.5 12 A3 3 0 1 0 2.5 12 Z', 'M15.5 12 A3 3 0 1 0 21.5 12 A3 3 0 1 0 15.5 12 Z'],
    f: [],
  },
  nocal: {
    s: ['M12 2.5 A3 3 0 1 0 12 8.5 A3 3 0 1 0 12 2.5 Z', 'M12 15.5 A3 3 0 1 0 12 21.5 A3 3 0 1 0 12 15.5 Z', 'M2.5 12 A3 3 0 1 0 8.5 12 A3 3 0 1 0 2.5 12 Z', 'M15.5 12 A3 3 0 1 0 21.5 12 A3 3 0 1 0 15.5 12 Z', 'M3 21 L21 3'],
    f: [],
  },
  stale: {
    s: ['M12 3 L22 20.5 H2 Z', 'M12 9.5 V14.5'],
    f: ['M12 16.6 A1.2 1.2 0 1 0 12 19 A1.2 1.2 0 1 0 12 16.6 Z'],
  },
  chevUp: { s: ['M4.5 15.5 L12 8 L19.5 15.5'], f: [] },
  chevDown: { s: ['M4.5 8.5 L12 16 L19.5 8.5'], f: [] },
  chevLeft: { s: ['M15.5 4.5 L8 12 L15.5 19.5'], f: [] },
  chevRight: { s: ['M8.5 4.5 L16 12 L8.5 19.5'], f: [] },
  steady: { s: ['M2 12 H22', 'M2 8 V16', 'M22 8 V16'], f: [] },
  bursts: { s: ['M1.5 17 H4.5 V7 H8 V17 H11.5 V7 H15 V17 H18.5 V7 H22.5 V17'], f: [] },
  learn: {
    s: ['M20 12 A8 8 0 1 1 15.5 4.9', 'M15.5 1.5 V5.2 H19.2'],
    f: ['M12 10 A2 2 0 1 0 12 14 A2 2 0 1 0 12 10 Z'],
  },
  range: {
    s: ['M2.5 14 H21.5', 'M2.5 10 V18', 'M21.5 10 V18', 'M8 14 V17', 'M12 14 V16', 'M16 14 V17', 'M12 3 V8', 'M9.5 5.5 L12 8 L14.5 5.5'],
    f: [],
  },
  antennas: {
    s: ['M12 9 A3 3 0 1 0 12 15 A3 3 0 1 0 12 9 Z', 'M12 8.5 V2.5', 'M7.5 7 L3.5 3.5', 'M16.5 7 L20.5 3.5', 'M12 15.5 V21.5'],
    f: [],
  },
  down: { s: ['M12 3 V17', 'M5 11 L12 18 L19 11'], f: [] },
  up: { s: ['M12 21 V7', 'M5 13 L12 6 L19 13'], f: [] },
  level: { s: ['M3 12 H21', 'M3 8 V16', 'M21 8 V16'], f: [] },
  sweep: { s: ['M2 17 L7 9 L11 14 L15 5 L19 12 L22 10'], f: [] },
  pick: {
    s: ['M2 19 H22', 'M5 19 V13', 'M9 19 V8', 'M13 19 V15', 'M17 19 V6'],
    f: [],
  },
};

const cache = new Map();
function paths(name) {
  let c = cache.get(name);
  if (!c) {
    const d = ICONS[name];
    if (!d) throw new Error('no icon ' + name);
    c = { s: d.s.map((p) => new Path2D(p)), f: d.f.map((p) => new Path2D(p)) };
    cache.set(name, c);
  }
  return c;
}

export const iconNames = Object.keys(ICONS);

export function icon(ctx, name, x, y, size, color, lw = 2) {
  const c = paths(name);
  ctx.save();
  ctx.translate(x, y);
  ctx.scale(size / 24, size / 24);
  ctx.lineWidth = lw;
  ctx.lineCap = 'round';
  ctx.lineJoin = 'round';
  ctx.strokeStyle = color;
  ctx.fillStyle = color;
  for (const p of c.s) ctx.stroke(p);
  for (const p of c.f) ctx.fill(p);
  ctx.restore();
}
