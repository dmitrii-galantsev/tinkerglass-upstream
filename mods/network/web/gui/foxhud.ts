// The Fox Hunt phone HUD. Layout and colours follow the goggles' HUD prototype (mods/foxhunt/hud/proto:
// theme.js, arrow.js, screens.js, README.md): the same arrow mesh and projection, state colours,
// four antenna colours, level range and 24-sector calibration ring, drawn in an 800x450 logical canvas
// that scales to a phone screen. Data comes only from the app's reported ui.state fields.

export interface FoxRow {
  index: number; kind: string; label: string; value: string; detail: string; tag: string;
  selectable: boolean; danger: boolean; selected: boolean; options: string[];
}
export interface FoxSnapshot {
  valid: boolean; req_match: boolean; app: string; active: boolean; open: boolean; alive: boolean;
  pid: number; keys: number; dropped: number; seq: number; screen: string; title: string; note: string;
  note_failed: boolean; text: string; sel: number; rows: FoxRow[]; fields: Record<string, string>;
  modal: { kind: string; title: string; text: string; sel: number } | null;
  status: { alive: boolean; tone: string; value: string; detail: string; short: string } | null;
  cal_files: { name: string; profile: number; exists: boolean; ok: boolean; error: string; mode: number; mode_label: string; grade: number; grade_label: string; freq_mhz: number; looks: number; made: number; cover: number; xerr: number; resid: number; split: number; discr: number; fb: number }[];
  setup: { profile: string; width: number; freq_mhz: number };
}

type Ctx = CanvasRenderingContext2D;
const C = {
  bg: "#03060b", plate: "rgba(8,18,31,0.96)", edge: "rgba(80,215,255,0.30)",
  text: "#e8f6ff", dim: "#7f9bb0", faint: "rgba(127,155,176,0.45)", cyan: [52, 229, 255],
  amber: [255, 163, 26], green: [53, 255, 147], red: [255, 64, 86], grey: [140, 152, 168],
  white: [255, 255, 255], ant: ["#ff5fd2", "#d6ff4a", "#2fe6c8", "#8f7dff"],
};
const rgb = (c: number[], a = 1) => `rgba(${c[0] | 0},${c[1] | 0},${c[2] | 0},${a})`;
const clamp = (x: number, a: number, b: number) => (x < a ? a : x > b ? b : x);
const num = (s: string | undefined, d = 0) => { const x = Number(s); return Number.isFinite(x) ? x : d; };
const W = 800, H = 450;

// From mods/foxhunt/hud/proto/arrow.js: the 7-point outline extruded to +-THICK, light and camera.
const OUTLINE = [[1, 0], [-0.1, 0.8], [0.1, 0.3], [-1, 0.3], [-1, -0.3], [0.1, -0.3], [-0.1, -0.8]];
const THICK = 0.12;
const CAP_TRIS = [[0, 1, 2], [0, 2, 5], [0, 5, 6], [2, 3, 4], [2, 4, 5]];
const LIGHT = (() => { const v = [-0.5, -0.6, -0.62]; const l = Math.hypot(v[0], v[1], v[2]); return v.map((x) => x / l); })();
const CAM_TILT = 25 * Math.PI / 180, CT = Math.cos(CAM_TILT), ST = Math.sin(CAM_TILT);

interface Face { v: number[]; n: number[]; shade: number; z: number }
function buildMeshFaces(): { verts: number[][]; faces: { v: number[]; n: number[] }[] } {
  const n = OUTLINE.length;
  const verts: number[][] = [];
  for (const z of [THICK, -THICK]) for (const [x, y] of OUTLINE) verts.push([x, y, z]);
  const faces: { v: number[]; n: number[] }[] = [
    { v: OUTLINE.map((_, i) => i), n: [0, 0, 1] },
    { v: OUTLINE.map((_, i) => i + n), n: [0, 0, -1] },
  ];
  for (let i = 0; i < n; i++) {
    const j = (i + 1) % n;
    const dx = OUTLINE[j][0] - OUTLINE[i][0], dy = OUTLINE[j][1] - OUTLINE[i][1];
    const l = Math.hypot(dx, dy) || 1;
    let area = 0;
    for (let k = 0; k < n; k++) { const a = OUTLINE[k], b = OUTLINE[(k + 1) % n]; area += a[0] * b[1] - b[0] * a[1]; }
    const nn = area > 0 ? [dy / l, -dx / l, 0] : [-dy / l, dx / l, 0];
    faces.push({ v: [i, j, j + n, i + n], n: nn });
  }
  return { verts, faces };
}
const MESH = buildMeshFaces();

function drawArrow3D(ctx: Ctx, az: number, el: number, cx: number, cy: number, body: number[], rim: number[], outlineOnly: boolean, dashed: boolean) {
  const D = Math.PI / 180;
  const ce = Math.cos(el * D), se = Math.sin(el * D), ca = Math.cos(az * D), sa = Math.sin(az * D);
  const f = [ce * ca, ce * sa, -se];
  // head frame: forward is the relative direction, up is the head's up; right = f x up
  let r = [f[1] * -1 - 0, 0 - f[0] * -1, 0];
  // f x (0,0,-1) = (f_y * -1 - 0, 0 - f_x * -1, 0) = (-f_y, f_x, 0)
  r = [-f[1], f[0], 0];
  const rl = Math.hypot(r[0], r[1], r[2]) || 1;
  r = [r[0] / rl, r[1] / rl, r[2] / rl];
  const t = [r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]];
  const F = 520, Z0 = 6, size = 1.25;
  const toCam = (p: number[]) => {
    const X = p[1], Y = p[2], Z = p[0];
    return [X, Y * CT - Z * ST, Y * ST + Z * CT];
  };
  const V = MESH.verts.map(([ax, ay, az2]) => {
    const p = [
      size * (ax * f[0] + ay * r[0] + az2 * t[0]),
      size * (ax * f[1] + ay * r[1] + az2 * t[1]),
      size * (ax * f[2] + ay * r[2] + az2 * t[2]),
    ];
    const c = toCam(p);
    c[2] += Z0;
    return { c, x: cx + (F * c[0]) / c[2], y: cy + (F * c[1]) / c[2] };
  });
  const nrm = (n: number[]) => toCam([
    n[0] * f[0] + n[1] * r[0] + n[2] * t[0],
    n[0] * f[1] + n[1] * r[1] + n[2] * t[1],
    n[0] * f[2] + n[1] * r[2] + n[2] * t[2],
  ]);
  const vis: Face[] = [];
  for (const fc of MESH.faces) {
    const nc = nrm(fc.n);
    let gx = 0, gy = 0, gz = 0;
    for (const k of fc.v) { gx += V[k].c[0]; gy += V[k].c[1]; gz += V[k].c[2]; }
    gx /= fc.v.length; gy /= fc.v.length; gz /= fc.v.length;
    if (nc[0] * gx + nc[1] * gy + nc[2] * gz >= 0) continue;
    const lam = Math.max(0, nc[0] * LIGHT[0] + nc[1] * LIGHT[1] + nc[2] * LIGHT[2]);
    vis.push({ v: fc.v, n: fc.n, shade: 0.35 + 0.65 * lam, z: gz });
  }
  vis.sort((a, b) => b.z - a.z);
  const path = (fc: Face) => {
    ctx.beginPath();
    fc.v.forEach((k, i) => { if (i) ctx.lineTo(V[k].x, V[k].y); else ctx.moveTo(V[k].x, V[k].y); });
    ctx.closePath();
  };
  if (!outlineOnly) {
    // halo behind the body, as the neon rim's soft glow in the prototype
    ctx.save();
    ctx.lineJoin = "round";
    const halo = new Path2D();
    for (const fc of vis) {
      fc.v.forEach((k, i) => { if (i) halo.lineTo(V[k].x, V[k].y); else halo.moveTo(V[k].x, V[k].y); });
      halo.closePath();
    }
    for (const [w, a] of [[30, 0.04], [20, 0.06], [12, 0.09], [6, 0.13]]) {
      ctx.lineWidth = w; ctx.strokeStyle = rgb(rim, a); ctx.stroke(halo);
    }
    ctx.restore();
    ctx.save();
    for (const fc of vis) {
      path(fc);
      const c = body.map((x) => Math.min(255, x * fc.shade));
      ctx.fillStyle = rgb(c, 0.82);
      ctx.fill();
      ctx.lineJoin = "round";
      ctx.lineWidth = 5.5; ctx.strokeStyle = rgb(rim, 0.18); ctx.stroke();
      ctx.lineWidth = 1.6; ctx.strokeStyle = rgb(rim.map((x) => x * 0.75 + 255 * 0.25), 0.95); ctx.stroke();
    }
    ctx.restore();
  } else {
    ctx.save();
    ctx.lineJoin = "round";
    ctx.lineWidth = 2.4;
    if (dashed) ctx.setLineDash([6, 5]);
    ctx.strokeStyle = rgb(rim, 0.95);
    for (const fc of vis) { path(fc); ctx.stroke(); }
    ctx.restore();
  }
}

function plate(ctx: Ctx, x: number, y: number, w: number, h: number, r = 12) {
  ctx.beginPath();
  ctx.moveTo(x + r, y);
  ctx.arcTo(x + w, y, x + w, y + h, r);
  ctx.arcTo(x + w, y + h, x, y + h, r);
  ctx.arcTo(x, y + h, x, y, r);
  ctx.arcTo(x, y, x + w, y, r);
  ctx.closePath();
  ctx.fillStyle = C.plate; ctx.fill();
  ctx.lineWidth = 1.5; ctx.strokeStyle = C.edge; ctx.stroke();
}

function text(ctx: Ctx, s: string, x: number, y: number, px: number, color: string, align: CanvasTextAlign = "left", weight = 600) {
  ctx.font = `${weight} ${px}px system-ui, -apple-system, sans-serif`;
  ctx.textAlign = align; ctx.textBaseline = "middle"; ctx.fillStyle = color;
  ctx.fillText(s, x, y);
}

function stateColor(onTarget: boolean, behind: boolean, low: boolean): { body: number[]; rim: number[] } {
  let body = C.cyan, rim = [86, 236, 255];
  if (behind) { body = C.amber; rim = [255, 224, 130]; }
  if (onTarget) { body = C.green; rim = [160, 255, 200]; }
  if (low) { body = C.grey; rim = [165, 176, 192]; }
  return { body, rim };
}

function stateTone(word: string): string {
  const w = word.toLowerCase();
  if (w.includes("fix") || w.includes("near")) return rgb(C.green);
  if (w.includes("behind") || w.includes("turn") || w.includes("stale")) return rgb(C.amber);
  if (w.includes("lost") || w.includes("no ") || w.includes("log")) return rgb(C.red);
  return rgb(C.cyan);
}

function drawHunt(ctx: Ctx, fox: FoxSnapshot, panelDim = false) {
  const f = fox.fields;
  const state = f.state || fox.title || "Searching";
  const ch = f.channel || String(fox.setup.freq_mhz || 0);
  const bw = f.bw || String(fox.setup.width || 10);
  const level = num(f.level_db, -127);
  const conf = num(f.conf, 0);
  const az = num(f.az, 0), el = num(f.el, 0);
  const ant = (f.ant || "-- -- -- --").trim().split(/\s+/).map((x) => (x === "--" ? NaN : Number(x)));
  const fixlike = ["fix", "near", "behind", "stale", "lost"].some((s) => state.toLowerCase().includes(s));
  const onTarget = fixlike && Math.abs(az) < 5 && Math.abs(el) < 10 && conf > 50 && !state.toLowerCase().includes("behind");
  const behind = state.toLowerCase().includes("behind");
  const low = conf < 20 || state.toLowerCase().includes("turn") || state.toLowerCase().includes("lost");
  const col = stateColor(onTarget, behind, low);
  const dashed = state.toLowerCase().includes("lost");

  // header
  text(ctx, "FOX HUNT", 16, 24, 18, rgb(C.cyan), "left", 700);
  const chip = `${ch} MHz  ${bw} MHz`;
  ctx.font = "650 17px system-ui, -apple-system, sans-serif";
  const cw = Math.max(150, ctx.measureText(chip).width + 36);
  plate(ctx, 128, 8, cw, 32, 10);
  text(ctx, chip, 144, 24, 17, C.text, "left", 650);
  ctx.font = "700 17px system-ui, -apple-system, sans-serif";
  const sw = ctx.measureText(state.toUpperCase()).width + 46;
  plate(ctx, W - sw - 14, 8, sw, 32, 10);
  text(ctx, state.toUpperCase(), W - 20, 24, 17, stateTone(state), "right", 700);

  // stage
  plate(ctx, 12, 52, 492, 294, 14);
  ctx.save();
  ctx.beginPath(); ctx.rect(12, 52, 492, 294); ctx.clip();
  // reticle at target direction in the head view
  const rx = 258 + 118 * Math.sin(az * Math.PI / 180) * Math.cos(el * Math.PI / 180);
  const ry = 188 - 118 * Math.sin(el * Math.PI / 180);
  ctx.strokeStyle = rgb(col.rim, low ? 0.45 : 0.7);
  ctx.lineWidth = 1.6;
  if (dashed) ctx.setLineDash([6, 5]);
  ctx.beginPath(); ctx.arc(rx, ry, clamp(46 - conf * 0.22, 18, 46), 0, Math.PI * 2); ctx.stroke();
  ctx.setLineDash([]);
  ctx.beginPath(); ctx.moveTo(rx - 8, ry); ctx.lineTo(rx + 8, ry); ctx.moveTo(rx, ry - 8); ctx.lineTo(rx, ry + 8); ctx.stroke();
  // horizon line
  ctx.strokeStyle = "rgba(127,155,176,0.22)"; ctx.lineWidth = 1;
  ctx.beginPath(); ctx.moveTo(32, 188); ctx.lineTo(484, 188); ctx.stroke();
  drawArrow3D(ctx, az, el, 258, 188, col.body, col.rim, low, dashed);
  ctx.restore();

  // stage numbers
  const range = f.range || "--";
  text(ctx, range, 28, 312, 28, C.text, "left", 700);
  text(ctx, `az ${az.toFixed(0)}\u00b0  el ${el.toFixed(0)}\u00b0  conf ${conf.toFixed(0)}%`, 28, 336, 16, C.dim, "left", 600);
  if (fox.note) text(ctx, fox.note.slice(0, 30), 480, 312, 17, fox.note_failed ? rgb(C.red) : rgb(C.amber), "right", 650);
  text(ctx, `marks ${f.marks ?? "0"}  radio ${f.radio ?? "--"}  fps ${f.fps ?? "--"}`, 480, 336, 15, C.dim, "right", 550);

  // antenna panel
  plate(ctx, 516, 52, 272, 294, 14);
  text(ctx, "ANTENNAS", 532, 74, 16, rgb(C.cyan), "left", 700);
  const lo = -95, hi = -30;
  const bw2 = 34, gap = 18, baseX = 548, baseY = 260, barH = 142;
  for (let i = 0; i < 4; i++) {
    const v = ant[i];
    const has = Number.isFinite(v);
    const frac = has ? clamp((v - lo) / (hi - lo), 0, 1) : 0;
    const x = baseX + i * (bw2 + gap);
    ctx.fillStyle = "rgba(22,40,58,0.9)";
    ctx.fillRect(x, baseY - barH, bw2, barH);
    if (has) {
      ctx.fillStyle = C.ant[i];
      ctx.globalAlpha = 0.92;
      ctx.fillRect(x, baseY - barH * frac, bw2, barH * frac);
      ctx.globalAlpha = 1;
    }
    ctx.strokeStyle = "rgba(150,215,255,0.32)"; ctx.lineWidth = 1;
    ctx.strokeRect(x, baseY - barH, bw2, barH);
    text(ctx, has ? String(Math.round(v)) : "--", x + bw2 / 2, baseY + 18, 16, C.text, "center", 650);
    text(ctx, `A${i + 1}`, x + bw2 / 2, baseY + 40, 15, C.dim, "center", 600);
  }
  // total level bar
  const lfrac = Number.isFinite(level) && level > -127 ? clamp((level - lo) / (hi - lo), 0, 1) : 0;
  text(ctx, Number.isFinite(level) && level > -127 ? `Level ${Math.round(level)} dBm` : "Level --", 532, 318, 16, C.dim, "left", 600);
  const lbx = 668, lby = 304, lbw = 102, lbh = 14;
  plate(ctx, lbx, lby, lbw, lbh, 7);
  ctx.fillStyle = rgb(C.cyan, 0.9);
  ctx.fillRect(lbx + 2, lby + 2, Math.max(0, (lbw - 4) * lfrac), lbh - 4);

  // footer: bearing ring and summary
  plate(ctx, 12, 356, 776, 84, 12);
  const cx = 54, cy = 398, R = 34, Rd = 29;
  ctx.fillStyle = "rgba(7,13,24,0.9)";
  ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.fill();
  ctx.strokeStyle = "rgba(150,215,255,0.55)"; ctx.lineWidth = 1.6;
  ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.stroke();
  ctx.strokeStyle = "rgba(150,215,255,0.24)"; ctx.lineWidth = 1;
  ctx.beginPath(); ctx.arc(cx, cy, Rd * 0.55, 0, Math.PI * 2); ctx.stroke();
  // head wedge pointing up (the phone shows head-relative bearing; the tracker is on the goggles)
  ctx.fillStyle = "rgba(150,235,255,0.24)";
  ctx.beginPath(); ctx.moveTo(cx, cy); ctx.arc(cx, cy, Rd, -Math.PI / 2 - 0.38, -Math.PI / 2 + 0.38); ctx.closePath(); ctx.fill();
  ctx.strokeStyle = "rgba(190,245,255,0.45)"; ctx.stroke();
  if (fixlike) {
    const a = az * Math.PI / 180;
    const px = cx + Math.sin(a) * (Rd - 6), py = cy - Math.cos(a) * (Rd - 6);
    ctx.fillStyle = rgb(col.rim, 0.95);
    ctx.beginPath(); ctx.arc(px, py, 4.5, 0, Math.PI * 2); ctx.fill();
    ctx.strokeStyle = "rgba(3,8,14,0.8)"; ctx.lineWidth = 1; ctx.stroke();
  }
  text(ctx, "head-relative bearing", 102, 374, 14, C.dim, "left", 600);
  text(ctx, range, 102, 400, 24, C.text, "left", 700);
  const tr = f.range && /ft|mi/.test(f.range) ? "ft" : "m";
  text(ctx, `dist ${f.dist_m && f.dist_m !== "0" ? f.dist_m + " " + tr : "--"}  cal ${f.cal || "None"}`, 102, 424, 15, C.dim, "left", 550);
  text(ctx, "heat map stays on goggles", 776, 424, 14, C.dim, "right", 500);
  if (panelDim) {
    ctx.fillStyle = "rgba(3,6,11,0.28)"; ctx.fillRect(0, 0, W, H);
  }
}

const CAL_BANDS = [[0.5, 0.68], [0.68, 0.82], [0.82, 0.95]]; // up, level, down radii as a share of the ring
function drawCal(ctx: Ctx, fox: FoxSnapshot) {
  const f = fox.fields;
  const mode = f.cal_mode || "Quick";
  const phase = f.cal || "Ready";
  const prog = clamp(num(f.cal_progress, 0), 0, 100);
  const hint = f.cal_hint && f.cal_hint !== "none" ? f.cal_hint : "";
  const why = f.cal_why && f.cal_why !== "none" ? f.cal_why : "";
  const failed = phase === "Failed" || why !== "";
  const done = ["Rough", "Usable", "Good", "Failed"].includes(phase);
  const resultColor = phase === "Good" ? rgb(C.green) : phase === "Usable" ? rgb(C.cyan) : phase === "Rough" ? rgb(C.amber) : failed ? rgb(C.red) : C.text;

  text(ctx, "LEARN ANTENNAS", 16, 24, 18, rgb(C.cyan), "left", 700);
  plate(ctx, W - 180, 8, 166, 32, 10);
  text(ctx, `${mode.toUpperCase()}  ${phase.toUpperCase()}`, W - 24, 24, 16, resultColor, "right", 700);

  plate(ctx, 12, 52, 776, 294, 14);
  const cx = 250, cy = 252, R = 132;
  // ring background
  ctx.fillStyle = "rgba(7,13,24,0.9)";
  ctx.beginPath(); ctx.arc(cx, cy, R + 8, 0, Math.PI * 2); ctx.fill();
  const bands = mode === "Full" ? [0, 1, 2] : [1];
  const totalCells = bands.length * 24;
  const filled = Math.round((prog / 100) * totalCells);
  const cellColors = ["#1e50be", "#2387ff", "#28d7ff", "#96f5ff"];
  let cellIdx = 0;
  for (const bi of bands) {
    const [r0f, r1f] = CAL_BANDS[bi];
    const r0 = R * r0f, r1 = R * r1f;
    for (let s = 0; s < 24; s++) {
      const a0 = (-90 + s * 15 + 1.1) * Math.PI / 180;
      const a1 = (-90 + (s + 1) * 15 - 1.1) * Math.PI / 180;
      const lit = done ? (!failed || prog >= 99) : cellIdx < filled;
      const shade = lit ? cellColors[Math.min(3, Math.floor(filled / Math.max(1, totalCells) * 4) + (phase === "Turning" ? 2 : 0))] : "rgba(20,34,52,0.85)";
      ctx.beginPath();
      ctx.arc(cx, cy, r1, a0, a1);
      ctx.arc(cx, cy, r0, a1, a0, true);
      ctx.closePath();
      ctx.fillStyle = lit ? shade : "rgba(20,34,52,0.85)";
      ctx.fill();
      ctx.strokeStyle = "rgba(80,140,170,0.25)"; ctx.lineWidth = 1; ctx.stroke();
      cellIdx++;
    }
  }
  // antenna arcs around the centre disc, as the prototype's four coloured arcs
  for (let i = 0; i < 4; i++) {
    const center = [-45, 45, 135, -135][i];
    const a0 = (center - 25 - 90) * Math.PI / 180, a1 = (center + 25 - 90) * Math.PI / 180;
    ctx.beginPath(); ctx.arc(cx, cy, 35, a0, a1);
    ctx.lineWidth = 5; ctx.strokeStyle = C.ant[i]; ctx.globalAlpha = 0.9; ctx.stroke(); ctx.globalAlpha = 1;
  }
  ctx.fillStyle = "rgba(6,14,26,0.95)";
  ctx.beginPath(); ctx.arc(cx, cy, 28, 0, Math.PI * 2); ctx.fill();
  ctx.strokeStyle = "rgba(150,215,255,0.5)"; ctx.lineWidth = 1.5; ctx.stroke();
  if (!done) {
    ctx.strokeStyle = rgb(C.cyan, 0.85); ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(cx, cy); ctx.lineTo(cx, cy - 26); ctx.stroke();
  } else if (!failed) {
    ctx.strokeStyle = rgb(C.green); ctx.lineWidth = 3.5; ctx.lineCap = "round";
    ctx.beginPath(); ctx.moveTo(cx - 9, cy); ctx.lineTo(cx - 2, cy + 8); ctx.lineTo(cx + 11, cy - 8); ctx.stroke();
  } else {
    ctx.strokeStyle = rgb(C.red); ctx.lineWidth = 3.5; ctx.lineCap = "round";
    ctx.beginPath(); ctx.moveTo(cx - 8, cy - 8); ctx.lineTo(cx + 8, cy + 8); ctx.moveTo(cx + 8, cy - 8); ctx.lineTo(cx - 8, cy + 8); ctx.stroke();
  }

  // right column: instructions and numbers
  const rowVal = (label: string) => fox.rows.find((r) => r.label.toLowerCase() === label.toLowerCase())?.value ?? "";
  const nowText = rowVal("Now") || hint || (phase === "Ready" ? "Face the drone, press OK" : phase === "Turning" ? "Turn slowly in place" : "");
  text(ctx, phase === "Ready" ? "STEP 1/2" : phase === "Turning" ? `STEP ${num(f.cal_step, 1) + 1}  ${prog.toFixed(0)}%` : "RESULT", 420, 90, 16, rgb(C.cyan), "left", 700);
  wrapText(ctx, nowText, 420, 124, 26, C.text, 340, 2, 700);
  const nextText = rowVal("Next") || hint || why;
  if (nextText) wrapText(ctx, nextText, 420, 204, 17, failed ? rgb(C.amber) : C.dim, 340, 3, 550);
  if (done) {
    text(ctx, phase === "Failed" ? (why ? `Failed: ${why}` : "Failed") : `Done: ${phase}`, 420, 286, 28, resultColor, "left", 700);
  }
  const level = num(f.level_db, -127);
  const lbarX = 420, lbarY = 306, lbarW = 320, lbarH = 14;
  text(ctx, "LEVEL", 420, 336, 14, C.dim, "left", 600);
  plate(ctx, lbarX + 58, 296, lbarW - 58, lbarH, 7);
  if (level > -127) {
    ctx.fillStyle = rgb(C.cyan, 0.9);
    ctx.fillRect(lbarX + 60, 298, Math.max(0, (lbarW - 64) * clamp((level + 95) / 65, 0, 1)), lbarH - 4);
  }
  text(ctx, level > -127 ? `${Math.round(level)} dBm` : "-- dBm", lbarX + lbarW, 336, 14, C.dim, "right", 600);

  // progress bar at the bottom of the plate
  const pbx = 30, pby = 316, pbw = 330, pbh = 16;
  plate(ctx, pbx, pby, pbw, pbh, 8);
  ctx.fillStyle = done && !failed ? rgb(C.green, 0.9) : failed ? rgb(C.red, 0.9) : rgb(C.cyan, 0.9);
  ctx.fillRect(pbx + 2, pby + 2, Math.max(0, (pbw - 4) * (done ? 1 : prog / 100)), pbh - 4);
  text(ctx, `${done ? 100 : Math.round(prog)}%`, cx, pby - 20, 18, C.text, "center", 700);
  text(ctx, fox.note || hint || "", cx, 370, 15, fox.note_failed ? rgb(C.red) : C.dim, "center", 550);
}

function wrapText(ctx: Ctx, s: string, x: number, y: number, px: number, color: string, maxW: number, maxLines: number, weight: number) {
  ctx.font = `${weight} ${px}px system-ui, -apple-system, sans-serif`;
  ctx.textAlign = "left"; ctx.textBaseline = "middle"; ctx.fillStyle = color;
  const words = s.split(/\s+/).filter(Boolean);
  let line = "", lines: string[] = [];
  for (const w of words) {
    const test = line ? line + " " + w : w;
    if (ctx.measureText(test).width > maxW && line) { lines.push(line); line = w; }
    else line = test;
  }
  if (line) lines.push(line);
  lines = lines.slice(0, maxLines);
  lines.forEach((l, i) => ctx.fillText(l, x, y + i * (px + 5)));
}

function drawSimple(ctx: Ctx, title: string, lines: string[], accent = rgb(C.cyan)) {
  plate(ctx, 12, 52, 776, 382, 14);
  text(ctx, title, 40, 96, 30, accent, "left", 700);
  lines.forEach((l, i) => text(ctx, l, 40, 146 + i * 34, 20, i === 0 ? C.text : C.dim, "left", i === 0 ? 650 : 500));
}

export function drawFoxCanvas(canvas: HTMLCanvasElement, fox: FoxSnapshot | null, installed: boolean, error = "") {
  if (canvas.width !== W) canvas.width = W;
  if (canvas.height !== H) canvas.height = H;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, W, H);
  ctx.fillStyle = C.bg; ctx.fillRect(0, 0, W, H);
  if (!fox) {
    drawSimple(ctx, error || "Fox Hunt companion", [installed ? "Connecting to the goggles..." : "Fox Hunt is not installed on the goggles."], rgb(C.cyan));
    return;
  }
  if (!fox.active) {
    drawSimple(ctx, fox.valid && !fox.req_match ? "Waiting for Fox Hunt to answer" : "Fox Hunt is not open", [
      installed ? "Start Fox Hunt on the goggles or tap Open Fox Hunt below." : "Install the Fox Hunt mod to use the companion.",
      fox.valid ? `Last screen: ${fox.screen || "none"}` : "",
    ].filter(Boolean), rgb(C.cyan));
    return;
  }
  if (fox.screen === "cal") drawCal(ctx, fox);
  else if (fox.screen === "hunt" || fox.screen === "panel") drawHunt(ctx, fox, fox.screen === "panel");
  else if (fox.screen === "pick") {
    const idx = fox.rows.findIndex((r) => r.selected);
    const sel = idx >= 0 ? fox.rows[idx] : null;
    drawSimple(ctx, "PICK CHANNEL", [
      sel ? `${sel.label} ${sel.value}`.trim() : (fox.title || "Fox Hunt"),
      `Width ${fox.fields.bw || fox.setup.width} MHz · last ${fox.setup.freq_mhz || "?"} MHz`,
      fox.note || "Choose a found channel and press OK to hunt.",
    ], rgb(C.cyan));
  } else if (fox.screen === "phase") {
    const f = fox.fields;
    const kind = f["map.on"] === "1" ? "MAP ANTENNAS" : f["axes.on"] === "1" ? "AXES CHECK" : "PHASE LOG";
    const lines = [
      `${kind}  ${fox.title || ""}`,
      fox.note || "",
      f.plog_state ? `log ${f.plog_state} step ${f.plog_step || "?"} time ${f.plog_t_s || "0"} s seg ${f.plog_seg || "0"}` : "",
      f["map.on"] === "1" ? `map ${f["map.step"] || ""} ${f["map.phase"] || ""} ${f["map.bar"] || "0"}% verdict ${f["map.verdict"] || "--"}` : "",
      f["axes.on"] === "1" ? `axes ${f["axes.step"] || ""} ${f["axes.phase"] || ""} ${f["axes.bar"] || "0"}% ${f["axes.axes"] || ""}` : "",
    ].filter(Boolean);
    drawSimple(ctx, kind, lines, rgb(C.cyan));
  } else {
    drawSimple(ctx, fox.screen ? fox.screen.toUpperCase() : "FOX HUNT", [fox.title || "", fox.note || "", fox.text || ""].filter(Boolean), rgb(C.cyan));
  }
}
