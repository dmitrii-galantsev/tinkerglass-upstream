#!/usr/bin/env python3
import json
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

from playwright.sync_api import sync_playwright

HERE = Path(__file__).resolve().parent
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE / "shots"
ONLY = set(sys.argv[2:])
SAFE = (160, 90, 1760, 990)

SCENARIOS = [
    ("01-search", dict(scene="SEARCH", adv=1.0)),
    ("02-turn", dict(scene="TURN", adv=1.2, head=(0, 0, 0))),
    ("03-fix", dict(scene="FIX", adv=2.0, head=(20, 0, 0))),
    ("04-behind", dict(scene="BEHIND", adv=2.0, head=(0, 0, 0))),
    ("05-near", dict(scene="NEAR", adv=2.0, head=(10, 0, 0))),
    ("06-lost", dict(scene="LOST", adv=12.0, head=(10, 0, 0), keep=True, pre="fh.setScene('FIX'); fh.setHead(10,0,0); fh.advance(3.0); fh.manual.setScene('LOST');")),
    ("07-nocal", dict(scene="NOCAL", adv=2.0, head=(0, 0, 0))),
    ("08-stale", dict(scene="STALE", adv=2.0, head=(40, 0, 0))),
    ("09-pick", dict(scene="PICK", adv=2.0)),
    ("10-cal", dict(scene="CAL", adv=0.1, calDemo=(0.8, 2), head=(35, 8, 0), P=dict(az=20, el=0), rate=30)),
    ("11-cal-spin", dict(scene="CAL", adv=40.0, spin=True)),
    ("arrow-ahead", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=0, el=0, conf=80, sigma=8))),
    ("arrow-ahead-offset", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=14, el=3, conf=80, sigma=8))),
    ("arrow-right", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=65, el=0, conf=80, sigma=8))),
    ("arrow-left", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=300, el=0, conf=80, sigma=8))),
    ("arrow-behind", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=180, el=0, conf=80, sigma=8))),
    ("arrow-above", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=10, el=55, conf=80, sigma=8))),
    ("arrow-below", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=20, el=-50, conf=80, sigma=8))),
    ("arrow-roll30", dict(scene="FIX", adv=2.0, head=(0, 0, 30), P=dict(az=30, el=5, conf=80, sigma=8))),
    ("arrow-lowconf", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=40, el=0, conf=15, sigma=30))),
    ("arrow-ambiguous", dict(scene="FIX", adv=2.0, head=(0, 0, 0), P=dict(az=35, el=0, conf=60, sigma=14), amb=True)),
    ("map-north-up", dict(scene="FIX", adv=2.0, head=(40, 0, 0), cfg=dict(minimap="north"))),
    ("map-1km", dict(scene="FIX", adv=2.0, head=(20, 0, 0), cfg=dict(mapRange="1 km"))),
    ("strip-on", dict(scene="FIX", adv=2.0, head=(20, 0, 0), cfg=dict(strip=True))),
    ("over-video", dict(scene="FIX", adv=2.0, head=(20, 0, 0), cfg=dict(backdrop=True))),
    ("trace-05s-nocal", dict(trace=5.0)),
    ("trace-12s-turn", dict(trace=12.0)),
    ("trace-17s-fix-ambiguous", dict(trace=17.0)),
    ("trace-35s-stale", dict(trace=35.0)),
    ("trace-38s-behind", dict(trace=38.2)),
    ("trace-45s-lost", dict(trace=45.0)),
    ("trace-53s-walking", dict(trace=53.0)),
    ("trace-59s-near", dict(trace=59.0)),
    ("fix-far-band", dict(scene="FIX", adv=2.0, head=(20, 0, 0), P=dict(conf=25, sigma=35, dist=900))),
]


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


TRACE_JS = """
async (a) => {
  const fh = window.__fh;
  await fh.loadTrace(a.file || 'trace.json');
  fh.hud.cfg = Object.assign({}, fh.defaultCfg, a.cfg || {});
  fh.tp = fh.trace.t0;
  fh.playing = true;
  fh.hud.reset();
  fh.advance(a.trace - fh.trace.t0);
  fh.playing = false;
  fh.clock(Math.ceil(fh.hud.T / 5) * 5);
  fh.render();
  return fh.boxes();
}
"""

JS = """
(a) => {
  const fh = window.__fh;
  fh.hud.cfg = Object.assign({}, fh.defaultCfg, a.cfg || {});
  fh.hud.reset(); fh.hud.pickData = null;
  fh.setHead(...(a.head || [0, 0, 0]));
  if (a.pre) eval(a.pre);
  if (!a.keep) fh.setScene(a.scene, a.spin ? { spin: true } : {});
  fh.setHead(...(a.head || [0, 0, 0]));
  Object.assign(fh.manual.P, a.P || {});
  if (a.amb) fh.manual.ambiguous = true;
  if (a.calDemo) fh.manual.fillCalDemo(...a.calDemo);
  if (a.rate !== undefined) fh.manual.rate = a.rate;
  fh.advance(a.adv || 1);
  if (a.rate !== undefined) fh.manual.rate = a.rate;
  fh.clock(Math.ceil(fh.hud.T / 5) * 5);
  fh.render();
  return fh.boxes();
}
"""


def check(name, boxes):
    problems = []
    for b in boxes:
        if b.get("free"):
            continue
        if b["x0"] < SAFE[0] - 1 or b["y0"] < SAFE[1] - 1 or b["x1"] > SAFE[2] + 1 or b["y1"] > SAFE[3] + 1:
            problems.append(f"outside safe: {b['id']} {b['x0']:.0f},{b['y0']:.0f},{b['x1']:.0f},{b['y1']:.0f}")
        if b.get("text") and b["px"] < 28:
            problems.append(f"small text: {b['id']} {b['px']}")
    tops = [b for b in boxes if b["id"].startswith("L:") or b["id"].startswith("chip:")]
    for i, a in enumerate(tops):
        for c in tops[i + 1:]:
            if a["id"].split(":")[0] == "chip" and c["id"].split(":")[0] == "chip":
                continue
            inside = lambda s, t: s["x0"] >= t["x0"] - 1 and s["y0"] >= t["y0"] - 1 and s["x1"] <= t["x1"] + 1 and s["y1"] <= t["y1"] + 1
            if inside(a, c) or inside(c, a):
                continue
            if a["x0"] < c["x1"] and c["x0"] < a["x1"] and a["y0"] < c["y1"] and c["y0"] < a["y1"]:
                problems.append(f"overlap: {a['id']} x {c['id']}")
    return problems


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    port = free_port()
    srv = subprocess.Popen([sys.executable, "-m", "http.server", str(port), "--bind", "127.0.0.1"], cwd=HERE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.6)
    exe = os.environ.get("CHROMIUM", "/usr/bin/chromium")
    bad = 0
    try:
        with sync_playwright() as p:
            kw = {"executable_path": exe} if exe and Path(exe).exists() else {}
            b = p.chromium.launch(headless=True, args=["--no-sandbox"], **kw)
            pg = b.new_page(viewport={"width": 1920, "height": 1080})
            logs = []
            pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}"))
            pg.on("pageerror", lambda e: logs.append(f"pageerror: {e}"))
            pg.goto(f"http://127.0.0.1:{port}/index.html?shot=1")
            pg.wait_for_function("window.__fhReady === true")
            scenarios = SCENARIOS
            if os.environ.get('TRACE_FILE'):
                scenarios = [(f"sim-{a}s", dict(trace=float(a), file=os.environ['TRACE_FILE'])) for a in os.environ.get('AT', '8,20,32,44,56').split(',')]
            for name, sc in scenarios:
                if ONLY and name not in ONLY:
                    continue
                boxes = pg.evaluate(TRACE_JS if 'trace' in sc else JS, sc)
                pg.locator("#hud").screenshot(path=str(OUT / f"{name}.png"))
                pr = check(name, boxes)
                print(("ok   " if not pr else "WARN ") + name)
                for x in pr:
                    print("     " + x)
                bad += len(pr)
            for l in logs:
                print(l)
            b.close()
    finally:
        srv.terminate()
    print("problems:", bad)


if __name__ == "__main__":
    main()
