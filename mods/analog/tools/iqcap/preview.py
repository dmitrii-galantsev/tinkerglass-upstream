# SPDX-License-Identifier: AGPL-3.0-or-later
# preview.py <dir with stream.cs8> <out.png> [pal]: one field from a simple offline decode of the first 90 ms
# (four antennas combined), for orientation only; prints the antennas' power shares. Needs numpy and Pillow.
import sys, numpy as np
from PIL import Image
d, outp = sys.argv[1], sys.argv[2]
pal = len(sys.argv) > 3 and sys.argv[3] == 'pal'
fs = 15.36e6
x = np.fromfile(d + '/stream.cs8', np.int8).astype(np.float32)[: 8 * 1400000].reshape(-1, 8)
z = x[:, 0::2] + 1j * x[:, 1::2]
# each antenna turned onto the strongest by their correlation over 4096 samples, weighed by amplitude
p = np.mean(np.abs(z) ** 2, axis=0); r = int(np.argmax(p)); W = 4096
y = np.zeros(len(z), complex)
for k in range(0, len(z), W):
    b = z[k:k + W]; c = b.conj().T @ b[:, r]
    y[k:k + W] = b @ (c / np.sqrt(abs(c[r]) + 1e-9))
f = np.angle(y[1:] * np.conj(y[:-1])); f = np.convolve(f, np.ones(4) / 4, mode='same')
L = fs / (15625.0 if pal else 15734.264); n_lines = int(len(f) / L) - 2
t = np.arange(n_lines)[:, None] * L + np.arange(int(L))[None, :]
img = np.interp(t, np.arange(len(f)), f)
prof = img.mean(0)
if (prof.mean() - prof.min()) < (prof.max() - prof.mean()): img = -img; prof = -prof
img = np.roll(img, -int(prof.argmin()) + 40, axis=1)
lm = img.mean(1); vs = np.where(lm < np.percentile(lm, 2))[0]; start = int(vs[0]) + 20 if len(vs) else 0
lines = 288 if pal else 240
field = img[start:start + lines, 170:int(L) - 20]
lo, hi = np.percentile(field, 1), np.percentile(field, 99.5)
Image.fromarray(np.clip((field - lo) / (hi - lo) * 255, 0, 255).astype(np.uint8)).resize((720, 576 if pal else 480), Image.BILINEAR).save(outp)
fi = np.angle(z[1:, r] * np.conj(z[:-1, r])); jumps = np.mean(np.abs(fi) > 2.2)
print('%s: power share %s %%, phase jumps on the strongest antenna %.1f%%, line-sync contrast %.2f' % (d, np.round(100 * p / p.sum()).astype(int), 100 * jumps, (prof.mean() - prof.min()) / (prof.std() + 1e-9)))
