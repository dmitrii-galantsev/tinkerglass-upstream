# SPDX-License-Identifier: AGPL-3.0-or-later
# cov4.py against a synthetic run written by cov4_test --write: reads it whole, and the fit finds the array.
import os
import subprocess
import sys
import tempfile
import types

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import cov4  # noqa: E402

exe = sys.argv[1]
with tempfile.TemporaryDirectory(dir="/tmp/opencode") as d:
    subprocess.run([exe, "--write", d, "20"], check=True)
    with open(os.path.join(d, "marks.txt"), "w") as f:
        f.write("mark 1 1000\nmark 2 2500000 map fold_l hold\nbad line\n")
    r = cov4.read(d)
    assert r["marks"] == [(1, 1000, ""), (2, 2500000, "map fold_l hold")], r["marks"]
    assert len(r["win"]) == 20001 and len(r["imu"]) == 2001 and r["trailing"] == 0, (len(r["win"]), len(r["imu"]))
    assert int(np.sum(r["mark"]["value"] == 1)) == 1
    t = cov4.window_times(r)
    assert abs((t[1] - t[0]) - 0.001) < 1e-6 and abs(t[0] - (0.2 + 0.0005)) < 0.0005, t[:2]
    cov4.summary(r, d)
    a = types.SimpleNamespace(t0=-1e9, t1=1e9, rate=20.0, inverse=False, starts=8)
    P, x, err = cov4.fit(r, a)
    truth = np.array([[0, 0, 0], [0, -0.10, 0], [-0.10, 0.03, 0.03], [-0.10, -0.13, 0.03]])
    assert np.abs(P - truth).max() < 0.003, P
    assert abs(np.degrees(x[-2]) - 30) < 1 and abs(np.degrees(x[-1]) - 5) < 1, np.degrees(x[-2:])
    assert np.sqrt(np.mean(err ** 2)) < 2
print("cov4.py: read and fit right (array within 3 mm, source within 1 degree)")
