#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Reads a cov4 run (cov4_fmt.h) and fits chain phase against head attitude (README.md, "cov4").

  cov4.py summary DIR
  cov4.py bearing DIR [--from S] [--to S]
  cov4.py plot DIR OUT.png [--from S] [--to S]
  cov4.py fit DIR [--from S] [--to S] [--rate HZ] [--inverse] [--starts N]
  cov4.py dec DIR            the decimated stream's shape and level

Needs numpy; plot needs matplotlib, fit needs scipy.
"""
import argparse
import json
import os
from pathlib import Path
import sys

import numpy as np

C = 299792458.0
PAIRS = [(0, 1), (0, 2), (0, 3), (1, 2), (1, 3), (2, 3)]
NAMES = ["01", "02", "03", "12", "13", "23"]

HDR = np.dtype([("magic", "<u4"), ("version", "<u4"), ("hdr_bytes", "<u4"), ("kind", "<u4"), ("rate_hz", "<u4"),
                ("window", "<u4"), ("mhz", "<u4"), ("gain", "<i4"), ("dec", "<u4"), ("bins", "<u4"),
                ("bin_every", "<u4"), ("flags", "<u4"), ("t0_mono_us", "<u8"), ("t0_real_us", "<u8"),
                ("snap_ms", "<u4"), ("snap_period_s", "<u4"), ("frame_samples", "<u4"), ("pad", "<u4"),
                ("rev", "S64"), ("reserved", "V112")])
R = [("type", "<u2"), ("len", "<u2")]
WIN = np.dtype(R + [("seq", "<u4"), ("sample", "<u8"), ("stream", "<u8"), ("fr_t_us", "<u8"), ("fr_end", "<u8"),
                    ("n", "<u4"), ("lost", "<u4"), ("gaps", "<u2"), ("gain", "i1"), ("flags", "u1"), ("peak", "u1", 4),
                    ("seg", "<u4"), ("frame", "<u4"), ("hseq", "<u2"), ("pad16", "<u2"), ("pad", "<u4"),
                    ("clip", "<u4", 4), ("pw", "<i8", 4), ("re", "<i8", 6), ("im", "<i8", 6)])
IMU = np.dtype(R + [("seq", "<u4"), ("mcu_t_us", "<u4"), ("pad", "<u4"), ("hub_t_us", "<u8"), ("recv_us", "<u8"),
                    ("q", "<f4", 4)])
GAP = np.dtype(R + [("missing", "<u4"), ("sample", "<u8"), ("stream", "<u8"), ("t_us", "<u8"), ("lost", "<u4"),
                    ("flags", "<u4")])
STAT = np.dtype(R + [("pad0", "<u4"), ("t_us", "<u8"), ("sample", "<u8"), ("stream", "<u8"), ("frames", "<u4"),
                     ("overruns", "<u4"), ("restarts", "<u4"), ("failed", "<u4"), ("ring_lost", "<u8"),
                     ("paused", "<u8"), ("pauses", "<u4"), ("gains", "<u4"), ("proc_cpu_us", "<u8"), ("cpu_us", "<u8"),
                     ("written", "<u8", 3), ("dropped", "<u8", 3), ("write_us", "<u8"), ("write_max_us", "<u4"),
                     ("queue_max", "<u4"), ("imu", "<u4"), ("imu_lost", "<u4"), ("imu_dropped", "<u4"),
                     ("hub_state", "<i4"), ("snaps", "<u4"), ("snaps_skipped", "<u4"), ("flips", "<u4"),
                     ("pad1", "<u4"), ("seq_missing", "<u8")])
SNAP = np.dtype(R + [("index", "<u4"), ("sample", "<u8"), ("stream", "<u8"), ("t_us", "<u8"), ("samples", "<u4"),
                     ("lost", "<u4")])
FLIP = np.dtype(R + [("seq", "<u4"), ("stream", "<u8"), ("pairs", "<u4"), ("chains", "<u4"), ("dphi", "<f4", 6)])
MARK = np.dtype(R + [("dev", "<u2"), ("code", "<u2"), ("value", "<i4"), ("pad", "<u4"), ("ev_us", "<u8"),
                     ("recv_us", "<u8")])
FIXED = {1: WIN, 2: IMU, 3: GAP, 4: STAT, 7: SNAP, 8: FLIP, 9: MARK}
KEYS = {158: "BACK", 28: "OK", 108: "UP", 103: "DOWN", 106: "LEFT", 105: "RIGHT"}
assert HDR.itemsize == 256 and WIN.itemsize == 216 and STAT.itemsize == 192 and MARK.itemsize == 32


def read(d):
    """All records of DIR/cov.bin: a dict of numpy arrays (win, imu, gap, stat, snap, flip, mark), events, bins."""
    b = open(os.path.join(d, "cov.bin"), "rb").read()
    h = np.frombuffer(b[:256], HDR)[0]
    if h["magic"] != 0x34564F43 or h["version"] != 1:
        raise SystemExit("not a cov4 file (version 1)")
    parts = {k: [] for k in FIXED}
    events, bins = [], []
    o = 256
    while o + 4 <= len(b):
        t, n = (int(v) for v in np.frombuffer(b, "<u2", 2, o))
        if n < 4 or o + n > len(b):
            break                       # a record cut short: the run was killed while writing
        if t in FIXED:
            parts[t].append(b[o:o + n])
        elif t == 5:
            t_us, stream = np.frombuffer(b, "<u8", 2, o + 8)
            events.append((int(t_us), int(stream), b[o + 24:o + n].split(b"\0")[0].decode(errors="replace")))
        elif t == 6:
            seq, = np.frombuffer(b, "<u4", 1, o + 4)
            k, blocks = np.frombuffer(b, "<u2", 2, o + 8)
            bins.append((int(seq), int(blocks), np.frombuffer(b, "<f4", int(k) * 16, o + 16).reshape(int(k), 16)))
        o += int(n)
    out = {name: np.frombuffer(b"".join(parts[t]), FIXED[t]) for t, name in
           [(1, "win"), (2, "imu"), (3, "gap"), (4, "stat"), (7, "snap"), (8, "flip"), (9, "mark")]}
    out.update(hdr=h, events=events, bins=bins, trailing=len(b) - o, marks=read_marks(d))
    options = Path(d) / "options.txt"
    out["options"] = dict(line.split("=", 1) for line in options.read_text().splitlines() if "=" in line) if options.exists() else {}
    return out


def phase_contract():
    return json.loads((Path(__file__).resolve().parents[3] / "foxhunt/contract.json").read_text())["phase"]


def phase_lag(r, bearing=False):
    opts = r["options"]
    if "phase_align_ms" in opts:
        return float(opts["phase_align_ms"]) / 1000
    return phase_contract()["align_ms"] / 1000 if bearing or "phase_window" in opts else 0


def covered(ti, t, gap_ms):
    ix = np.clip(np.searchsorted(ti, t), 1, len(ti) - 1)
    return (t >= ti[0]) & (t <= ti[-1]) & (ti[ix] - ti[ix - 1] <= gap_ms * .001)


def read_marks(d):
    """Fox Hunt's marks.txt beside cov.bin: (number, CLOCK_MONOTONIC us, what) per line `mark <n> <us> [what]`; what is
    empty on older logs, `clear`, `centre`, `<spot> start|end` or `map <step> <phase>`."""
    p = os.path.join(d, "marks.txt")
    if not os.path.exists(p):
        return []
    out = []
    for line in open(p):
        f = line.split()
        if len(f) >= 3 and f[0] == "mark" and f[1].isdigit() and f[2].isdigit():
            out.append((int(f[1]), int(f[2]), " ".join(f[3:])))
    return out


def window_times(r):
    """Each window's middle on CLOCK_MONOTONIC (s from the header's t0): the sample clock, placed per segment by the
    earliest frame arrivals (arrivals are late by USB and scheduling, never early). The radio's clock and the
    goggles' differ by tens of ppm (milliseconds over a run of minutes), so a segment of 20 s or more gets a line
    through the earliest arrival of every 2 s instead of one offset."""
    w, h = r["win"], r["hdr"]
    rate = float(h["rate_hz"])
    t = np.zeros(len(w))
    for s in np.unique(w["seg"]):
        m = w["seg"] == s
        ts = w["fr_end"][m].astype(float) / rate * 1e6
        off = w["fr_t_us"][m].astype(float) - ts
        corr = np.full(len(ts), off.min())
        if ts[-1] - ts[0] >= 20e6:
            b = ((ts - ts[0]) // 2e6).astype(int)
            lo = np.array([off[b == k].min() for k in np.unique(b)])
            at = np.array([ts[b == k][np.argmin(off[b == k])] for k in np.unique(b)])
            co = np.polyfit(at - ts[0], lo, 1)
            line = np.polyval(co, ts - ts[0])
            corr = line - np.max(np.polyval(co, at - ts[0]) - lo)
        t[m] = (w["stream"][m] + w["n"][m] / 2.0) / rate * 1e6 + corr
    return (t - float(h["t0_mono_us"])) * 1e-6


def quat_interp(t_imu, q, t):
    q = q.astype(float).copy()
    for i in range(1, len(q)):
        if np.dot(q[i], q[i - 1]) < 0:
            q[i] = -q[i]
    o = np.stack([np.interp(t, t_imu, q[:, k]) for k in range(4)], 1)
    return o / np.linalg.norm(o, axis=1, keepdims=True)


def ypr(q):
    w, x, y, z = q.T
    sp = np.clip(2 * (w * y - z * x), -1, 1)
    return (np.degrees(np.arctan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z))), np.degrees(np.arcsin(sp)),
            np.degrees(np.arctan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y))))


def rotmat(q):
    w, x, y, z = q.T
    return np.stack([np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)], -1),
                     np.stack([2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)], -1),
                     np.stack([2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)], -1)], -2)


def pairs(w):
    """Pair phasors normalised by the powers: |c| is the coherence, arg c the phase of chain i against chain j."""
    pw = w["pw"].astype(float)
    c = w["re"].astype(float) + 1j * w["im"].astype(float)
    den = np.sqrt(np.stack([pw[:, i] * pw[:, j] for i, j in PAIRS], 1))
    return c / np.where(den > 0, den, 1)


def summary(r, d):
    h, w, st = r["hdr"], r["win"], r["stat"]
    print(f"{d}: {h['mhz']} MHz, gain {h['gain']}, window {h['window']} at {h['rate_hz'] / 1e6:g} MS/s, dec {h['dec']}, "
          f"bins {h['bins']}, hook {h['rev'].decode() or '?'}, flags {h['flags']:#x}")
    if len(w):
        t = window_times(r)
        print(f"windows {len(w)} over {t[-1] - t[0]:.1f} s, segments {len(np.unique(w['seg']))}, samples {int(w['n'].sum())}, "
              f"lost {int(w['lost'].sum())} in {int(w['gaps'].sum())} gaps, windows with clipping {int(np.sum(w['flags'] & 1))}, "
              f"clipped components {w['clip'].sum(0).tolist()}")
        c = pairs(w)
        print("coherence median per pair: " + " ".join(f"{n} {np.median(np.abs(c[:, k])):.3f}" for k, n in enumerate(NAMES)))
        print("power share per chain (median): " + " ".join(f"{x:.2f}" for x in np.median(w["pw"] / w["pw"].sum(1, keepdims=True), 0)))
    if len(r["imu"]):
        im = r["imu"]
        dt = np.diff(im["hub_t_us"].astype(float)) * 1e-3
        print(f"imu {len(im)} samples, {np.median(dt):.1f} ms apart (max {dt.max():.1f}), seq gaps {int(np.sum(np.diff(im['seq'].astype(np.int64)) - 1))}, "
              f"receive minus hub time median {np.median(im['recv_us'].astype(float) - im['hub_t_us']) * 1e-3:.2f} ms")
    print(f"gaps {len(r['gap'])} ({int(np.sum(r['gap']['flags'] & 1))} receiver pauses), flips {len(r['flip'])}, snapshots {len(r['snap'])}, marks {int(np.sum(r['mark']['value'] == 1))}, "
          f"events {len(r['events'])}, bins records {len(r['bins'])}, bytes after the last whole record {r['trailing']}")
    for f in r["flip"]:
        print(f"  flip at window {f['seq']}: pairs {f['pairs']:#04x}, chains {f['chains']:#x}, dphi {np.round(f['dphi']).tolist()}")
    t0 = float(h["t0_mono_us"])
    for t_us, _, text in r["events"]:
        print(f"  {(t_us - t0) * 1e-6:8.3f} s  {text}")
    for m in r["mark"][r["mark"]["value"] == 1]:
        print(f"  {(m['ev_us'] - t0) * 1e-6:8.3f} s  mark: {KEYS.get(int(m['code']), m['code'])} (event{m['dev']})")
    for n, t_us, what in r["marks"]:
        print(f"  {(t_us - t0) * 1e-6:8.3f} s  mark {n} (Fox Hunt{', ' + what if what else ''})")
    if len(st):
        s = st[-1]
        dur = (s["t_us"] - t0) * 1e-6
        print(f"last stat: radio overruns {s['overruns']}, ring lost {s['ring_lost']}, seq missing {s['seq_missing']}, restarts "
              f"{s['restarts']}, gain changes {s['gains']}, pauses {s['pauses']}; processing cpu {s['proc_cpu_us'] * 1e-4 / max(dur, 1e-9):.1f} %, "
              f"written {s['written'].sum() * 1e-6:.1f} MB, dropped {s['dropped'].tolist()}, write busy {s['write_us'] * 1e-4 / max(dur, 1e-9):.1f} %, "
              f"longest write {s['write_max_us'] / 1000:.0f} ms, queue max {s['queue_max']}")


def select(r, a):
    w = r["win"]
    t = window_times(r)
    m = (w["n"] == r["hdr"]["window"]) & (t >= a.t0) & (t <= a.t1)
    return w[m], t[m]


def plot(r, a):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    w, t = select(r, a)
    c = pairs(w)
    fig, ax = plt.subplots(5, 1, figsize=(14, 14), sharex=True)
    for k in range(4):
        ax[0].plot(t, 10 * np.log10(np.maximum(w["pw"][:, k] / w["n"], 1e-3)), lw=0.6, label=f"chain {k}")
    ax[0].set_ylabel("power dB (int8 units)")
    ax[0].legend(loc="upper right", ncol=4)
    for k, n in enumerate(NAMES[:3]):
        ax[1].plot(t, np.degrees(np.angle(c[:, k])), ".", ms=1, label=n)
    for k, n in enumerate(NAMES[3:]):
        ax[2].plot(t, np.degrees(np.angle(c[:, k + 3])), ".", ms=1, label=n)
    for x in (ax[1], ax[2]):
        x.set_ylim(-180, 180)
        x.set_ylabel("pair phase deg")
        x.legend(loc="upper right", ncol=3, markerscale=8)
    for k, n in enumerate(NAMES):
        ax[3].plot(t, np.abs(c[:, k]), lw=0.5, label=n)
    ax[3].set_ylabel("coherence")
    ax[3].legend(loc="lower right", ncol=6)
    im = r["imu"]
    if len(im):
        ti = (im["hub_t_us"].astype(float) - float(r["hdr"]["t0_mono_us"])) * 1e-6
        ti -= phase_lag(r)
        m = (ti >= a.t0) & (ti <= a.t1)
        y, p, ro = ypr(im["q"][m].astype(float))
        ax[4].plot(ti[m], np.degrees(np.unwrap(np.radians(y))), label="yaw")
        ax[4].plot(ti[m], p, label="pitch")
        ax[4].plot(ti[m], ro, label="roll")
        ax[4].legend(loc="upper right")
    ax[4].set_ylabel("head deg")
    ax[4].set_xlabel("s (CLOCK_MONOTONIC from the start)")
    t0 = float(r["hdr"]["t0_mono_us"])
    for mk in r["mark"][r["mark"]["value"] == 1]:
        for x in ax:
            x.axvline((mk["ev_us"] - t0) * 1e-6, color="k", lw=0.8)
    for _, t_us, _what in r["marks"]:
        for x in ax:
            x.axvline((t_us - t0) * 1e-6, color="k", lw=0.8)
    for f in r["flip"]:
        tt = t[np.searchsorted(w["seq"], f["seq"])] if len(w) and f["seq"] <= w["seq"][-1] else None
        if tt is not None:
            for x in ax:
                x.axvline(tt, color="r", lw=0.5, ls=":")
    fig.tight_layout()
    fig.savefig(a.out, dpi=110)
    print("wrote", a.out)


def fit(r, a):
    """phi_i = k p_i . v + o_i, v the source's direction in the head frame, v = R(q)^T u (u fixed in the world).
    Fits p_1..p_3 (p_0 = 0), one offset per chain and stream segment, and u, on the pair phasors weighted by coherence.
    Phase is ambiguous for baselines over lambda/2, so the fit starts from a grid of directions and random arrays."""
    from scipy.optimize import least_squares
    w, t = select(r, a)
    if not len(w) or len(r["imu"]) < 2:
        raise SystemExit("fit needs windows and head attitude")
    k_wave = 2 * np.pi * r["hdr"]["mhz"] * 1e6 / C
    win_s = r["hdr"]["window"] / r["hdr"]["rate_hz"]
    step = max(1, int(round(1.0 / a.rate / win_s)))
    c = pairs(w)
    n = len(c) // step * step
    seg = w["seg"][:n:step]
    c = c[:n].reshape(-1, step, 6).mean(1)
    t = t[:n].reshape(-1, step).mean(1)
    coh = np.abs(c)
    keep = coh.min(1) > 0.3
    c, t, seg, coh = c[keep], t[keep], seg[keep], coh[keep]
    z = c / np.abs(c)
    ti = (r["imu"]["hub_t_us"].astype(float) - float(r["hdr"]["t0_mono_us"])) * 1e-6
    lag = phase_lag(r)
    t += lag
    inside = covered(ti, t, phase_contract()["max_imu_gap_ms"] if lag else np.inf)
    if not inside.any():
        raise SystemExit("no matching attitude")
    t, seg, z, coh = t[inside], seg[inside], z[inside], coh[inside]
    q = quat_interp(ti, r["imu"]["q"], t)
    Rm = rotmat(q)
    segs, si = np.unique(seg, return_inverse=True)
    I = np.array([i for i, _ in PAIRS])
    J = np.array([j for _, j in PAIRS])

    def model(x):
        P = np.vstack([np.zeros(3), x[:9].reshape(3, 3)])
        o = np.hstack([np.zeros((len(segs), 1)), x[9:9 + 3 * len(segs)].reshape(len(segs), 3)])
        az, el = x[-2:]
        u = np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), np.sin(el)])
        v = np.einsum("nji,j->ni", Rm, u) if not a.inverse else np.einsum("nij,j->ni", Rm, u)
        ph = k_wave * v @ P.T + o[si]
        return ph[:, I] - ph[:, J]

    def resid(x):
        e = (z - np.exp(1j * model(x))) * coh
        return np.concatenate([e.real.ravel(), e.imag.ravel()])

    def vdir(az, el):
        u = np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), np.sin(el)])
        return np.einsum("nji,j->ni", Rm, u) if not a.inverse else np.einsum("nij,j->ni", Rm, u)

    # coarse: for each source direction on a grid, each chain against chain 0 alone is a 3-D periodogram over its
    # position (1 cm steps within +-18 cm); the directions whose three peaks are highest are refined with the full model
    sub = np.linspace(0, len(z) - 1, min(len(z), 150)).astype(int)
    g = np.arange(-0.18, 0.1801, 0.01)
    B = np.stack(np.meshgrid(g, g, g, indexing="ij"), -1).reshape(-1, 3)
    B = B[np.linalg.norm(B, axis=1) <= 0.2]
    cand = []
    for el in np.radians(np.arange(-40, 41, 10)):
        for az in np.radians(np.arange(0, 360, 10 / max(np.cos(el), 0.2))):
            V = vdir(az, el)[sub]
            E = np.exp(1j * k_wave * (V @ B.T))                 # phase of chain i minus chain 0 is k (p_i - p_0) . v
            score, best_b = 0.0, []
            for i in range(3):
                zz = z[sub, i] * coh[sub, i]                    # pair 0i: phi_0 - phi_i = -k p_i . v - o_i
                pg = np.abs(zz @ E)
                kb = int(np.argmax(pg))
                score += pg[kb] / np.sum(coh[sub, i])
                best_b.append(B[kb])
            cand.append((score, az, el, np.array(best_b)))
    cand.sort(key=lambda c: -c[0])
    best = None
    for score, az, el, bb in cand[: a.starts]:
        o0 = np.angle(np.mean(np.conj(z[:, :3]) * np.exp(-1j * k_wave * (vdir(az, el) @ bb.T)), 0))
        x0 = np.concatenate([bb.ravel(), np.tile(o0, len(segs)), [az, el]])
        res = least_squares(resid, x0, method="lm", max_nfev=400)
        if best is None or res.cost < best.cost:
            best = res
    x = best.x
    err = np.degrees(np.angle(z * np.exp(-1j * model(x))))
    P = np.vstack([np.zeros(3), x[:9].reshape(3, 3)])
    az, el = np.degrees(x[-2:])
    print(f"fit over {len(z)} points ({t[0]:.1f}..{t[-1]:.1f} s, {a.rate:g} Hz, {len(segs)} segment(s)), {a.starts} starts, "
          f"{'R u' if a.inverse else 'R^T u'}")
    print(f"source: azimuth {(az + 180) % 360 - 180:.1f} deg (yaw is relative), elevation {el:.1f} deg")
    for i in range(1, 4):
        print(f"antenna {i} from antenna 0: x {P[i][0] * 100:6.2f} y {P[i][1] * 100:6.2f} z {P[i][2] * 100:6.2f} cm, |b| {np.linalg.norm(P[i]) * 100:.2f} cm")
    for k, (i, j) in enumerate(PAIRS):
        print(f"pair {NAMES[k]}: baseline {np.linalg.norm(P[i] - P[j]) * 100:6.2f} cm, residual rms {np.sqrt(np.mean(err[:, k] ** 2)):.1f} deg")
    o = x[9:9 + 3 * len(segs)].reshape(len(segs), 3)
    for s, row in zip(segs, o):
        print(f"segment {s}: offsets of chains 1..3 against 0: " + " ".join(f"{(np.degrees(v) + 180) % 360 - 180:.1f}" for v in row))
    return P, x, err


def bearing(r, a):
    cfg = phase_contract()
    w, t = select(r, a)
    im, h = r["imu"], r["hdr"]
    if not len(w) or len(im) < 2:
        raise SystemExit("bearing needs windows and head attitude")
    stride = int(np.ceil(cfg["sample_ms"] * .001 * h["rate_hz"] / h["window"]))
    m = (w["seq"] % stride == 0) & (w["flags"] == 0) & (w["lost"] == 0) & (w["gaps"] == 0)
    w, t = w[m], t[m] + phase_lag(r, bearing=True)
    ti = (im["hub_t_us"].astype(float) - float(h["t0_mono_us"])) * 1e-6
    m = covered(ti, t, cfg["max_imu_gap_ms"])
    w, q = w[m], quat_interp(ti, im["q"], t[m])
    yaw, pitch, roll = ypr(q)
    good = w["pw"] * cfg["power_ratio"] >= w["pw"].max(axis=1, keepdims=True)
    z = pairs(w)[:, 3:]
    for k, (i, j) in enumerate(PAIRS[3:]):
        z[~(good[:, i] & good[:, j]), k] = 0
    z[np.abs(z) < float(r["options"].get("phase_min_coh", 60)) * .01] = 0
    m = (z != 0).any(axis=1)
    level = (np.abs(pitch) <= cfg["max_pitch_deg"]) & (np.abs(roll) <= cfg["max_roll_deg"])
    if not m.any():
        print("Sweep more: no usable level windows")
        return
    pos = np.array([cfg[f"chain{i}_fru_cm"] for i in (1, 2, 3)]) * [0.01, 0.01, -0.01]
    base = (pos[[0, 0, 1]] - pos[[1, 2, 2]]) * (2 * np.pi * h["mhz"] * 1e6 / C)
    step = cfg["grid_deg"]
    grid = np.arange(-180, 180, step)
    el = np.radians(cfg["down_deg"])
    u = np.stack([np.cos(el) * np.cos(np.radians(grid)), np.cos(el) * np.sin(np.radians(grid)), np.full(len(grid), np.sin(el))])
    starts = np.r_[0, np.nonzero((np.diff(w["seg"]) != 0) | (np.diff(w["gain"]) != 0))[0] + 1, len(w)]
    for lo, hi in zip(starts[:-1], starts[1:]):
        ix = np.flatnonzero(m[lo:hi]) + lo
        flat = yaw[ix[level[ix]]]
        span = np.ptp(np.degrees(np.unwrap(np.radians(flat)))) if len(flat) else 0
        print(f"segment {w['seg'][lo]}, gain {w['gain'][lo]}: {len(flat)} level samples, sweep {span:.1f} deg")
        weights = np.abs(z[ix]).sum(axis=0)
        if span < cfg["sweep_deg"] or len(flat) < 3 or not (weights >= 3).any():
            print("Sweep more")
            continue
        sums = np.zeros((3, len(grid)), dtype=complex)
        for j in range(0, len(ix), 256):
            part = ix[j:j + 256]
            phi = (base @ rotmat(q[part]).transpose(0, 2, 1)) @ u
            sums += (z[part, :, None] * np.exp(-1j * phi)).sum(axis=0)
        score = (np.abs(sums[weights >= 3]) / weights[weights >= 3, None]).mean(axis=0)

        def peak(mask):
            i = np.argmax(np.where(mask, score, -1))
            l, c, rr = score[i - 1], score[i], score[(i + 1) % len(grid)]
            dx = .5 * (rr - l) / (2 * c - l - rr) if c > max(l, rr) else 0
            return (grid[i] + step * dx + 180) % 360 - 180, c + .25 * dx * (rr - l)

        best, rb = peak(True)
        other, ro = peak(np.abs((grid - best + 180) % 360 - 180) > cfg["runner_deg"])
        print(f"best {best:+.1f} deg R {rb:.3f}, runner-up {other:+.1f} deg R {ro:.3f}, margin {rb - ro:.3f}")
        if "reference_yaw" in r["options"]:
            ref = float(r["options"]["reference_yaw"])
            print(f"reference {ref:+.1f} deg, difference {(best - ref + 180) % 360 - 180:+.1f} deg")


def dec(d):
    r = read(d)
    raw = open(os.path.join(d, "dec.bin"), "rb").read()
    h = np.frombuffer(raw[:256], HDR)[0]
    x = np.frombuffer(raw[256:], "<i2")
    x = x[: len(x) // 8 * 8].reshape(-1, 8).astype(float)
    z = x[:, 0::2] + 1j * x[:, 1::2]
    print(f"dec.bin: {len(z)} samples of 4 chains, box sums of {h['dec']} at {h['rate_hz'] / h['dec'] / 1e6:g} MS/s, "
          f"rms per chain {np.sqrt(np.mean(np.abs(z) ** 2, 0)).round(1).tolist()}; gaps in cov.bin: {len(r['gap'])} "
          f"(GAP.sample / dec is where each falls)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["summary", "plot", "fit", "bearing", "dec"])
    ap.add_argument("dir")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--from", dest="t0", type=float, default=-1e9)
    ap.add_argument("--to", dest="t1", type=float, default=1e9)
    ap.add_argument("--rate", type=float, default=100.0, help="fit: points a second (windows averaged)")
    ap.add_argument("--inverse", action="store_true", help="fit: v = R(q) u instead of R(q)^T u")
    ap.add_argument("--starts", type=int, default=8, help="fit: best grid directions refined")
    a = ap.parse_args()
    if a.cmd == "dec":
        return dec(a.dir)
    r = read(a.dir)
    if a.cmd == "summary":
        summary(r, a.dir)
    elif a.cmd == "bearing":
        bearing(r, a)
    elif a.cmd == "plot":
        if not a.out:
            sys.exit("plot needs OUT.png")
        plot(r, a)
    else:
        fit(r, a)


if __name__ == "__main__":
    main()
