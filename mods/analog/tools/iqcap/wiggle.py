#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""usage: wiggle.py <imu.csv> <outdir> <burst.cs8>:<t_start_us>:<t_end_us> [...]"""
import sys, os, numpy as np
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

FS, WIN, LAM = 15.36e6, 2048, 5.26
PAIRS = [(0, 1), (0, 2), (0, 3), (1, 2), (1, 3), (2, 3)]

def unwrap_deg(a): return np.degrees(np.unwrap(np.radians(a)))

def burst(path, t0, t1, imu, tag, outdir):
    raw = np.fromfile(path, np.int8).reshape(-1, 8).astype(np.float32)
    x = raw[:, 0::2] + 1j * raw[:, 1::2]
    n = len(x) // WIN
    xw = x[:n * WIN].reshape(n, WIN, 4)
    tw = t0 + (np.arange(n) + 0.5) * WIN / FS * 1e6 * ((t1 - t0) / (len(x) / FS * 1e6))
    ph, mag = {}, {}
    for i, j in PAIRS:
        c = (xw[:, :, i] * np.conj(xw[:, :, j])).sum(1)
        pw = np.sqrt((abs(xw[:, :, i]) ** 2).sum(1) * (abs(xw[:, :, j]) ** 2).sum(1))
        ph[i, j] = unwrap_deg(np.degrees(np.angle(c))); mag[i, j] = abs(c) / pw
    m = (imu[:, 0] >= t0 - 2e5) & (imu[:, 0] <= t1 + 2e5)
    if m.sum() < 10: print(f"{tag}: no imu samples in span"); return
    it = imu[m, 0]; yaw = unwrap_deg(imu[m, 6]); pit = imu[m, 7]; rol = imu[m, 8]
    ya = np.interp(tw, it, yaw)
    inside = (tw >= it[0]) & (tw <= it[-1])
    print(f"{tag}: {n} windows, imu {m.sum()} samples, yaw range {np.ptp(yaw):.1f} deg, pitch {np.ptp(pit):.1f}, roll {np.ptp(rol):.1f}")
    fig, ax = plt.subplots(3, 1, figsize=(10, 9), sharex=True)
    ts = (tw - t0) / 1e6
    for p, v in ph.items(): ax[0].plot(ts, v - v[0], label=f"{p[0]}{p[1]}")
    ax[0].set_ylabel("phase diff (deg, unwrapped, from 0)"); ax[0].legend(ncol=6)
    ax[1].plot((it - t0) / 1e6, yaw - yaw[0], label="yaw"); ax[1].plot((it - t0) / 1e6, pit - pit[0], label="pitch"); ax[1].plot((it - t0) / 1e6, rol - rol[0], label="roll")
    ax[1].set_ylabel("deg"); ax[1].legend()
    for p, v in mag.items(): ax[2].plot(ts, v, label=f"{p[0]}{p[1]}")
    ax[2].set_ylabel("|c_ij|"); ax[2].set_xlabel("s from burst start"); ax[2].set_ylim(0, 1.05)
    fig.suptitle(tag); fig.tight_layout(); fig.savefig(os.path.join(outdir, f"wiggle_{tag}.png"), dpi=90); plt.close(fig)
    if inside.sum() < 8 or np.ptp(ya[inside]) < 0.5: print("  yaw barely moves: no slope"); return
    print("  pair  corr   slope(deg/deg)  baseline(cm, cos=1)  fit_resid(deg)")
    for p, v in ph.items():
        a, b = ya[inside], v[inside]
        r = np.corrcoef(a, b)[0, 1]; k, k0 = np.polyfit(a, b, 1)
        bl = abs(k) * LAM / (2 * np.pi)
        res = np.std(b - (k * a + k0))
        print(f"  {p[0]}{p[1]}  {r:+.3f}  {k:+8.3f}  {bl:8.2f}{'' if 2 <= bl <= 20 else ' (outside 2-20)'}  {res:.1f}")

def main():
    imu = np.genfromtxt(sys.argv[1], delimiter=",", skip_header=1)
    os.makedirs(sys.argv[2], exist_ok=True)
    for k, a in enumerate(sys.argv[3:], 1):
        path, t0, t1 = a.rsplit(":", 2)
        burst(path, float(t0), float(t1), imu, f"b{k:02d}", sys.argv[2])

if __name__ == "__main__": main()
