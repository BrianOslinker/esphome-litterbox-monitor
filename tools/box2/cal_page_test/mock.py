#!/usr/bin/env python3
"""Serve the calibration page with a pretend scale: python3 mock.py [port] [--stiff] [--swap]

It places the weight wherever the page asks (GET /sim?place=x,y or off overrides
that; auto turns it back on). --stiff: a plate that never twists. --swap: cells
2 and 3 answer on each other's input. Snapshots take 0.6 s instead of 5 s.
"""
import json, random, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

PAGE = Path(__file__).resolve().parents[3] / "components/cal_page/index.html"
SPOTS = [None, (.08, .92), (.92, .92), (.92, .08), (.08, .08), None, (.5, .92), (.92, .5), (.5, .08), (.08, .5), None, (.5, .5), None]
G = [.0102, .0094, -.0099, .0105]  # g per count; cell 3's signal wires swapped
Z = [81000., -12000., 50000., 23000.]
stiff, swap = "--stiff" in sys.argv, "--swap" in sys.argv
st = dict(t0=time.time() - 85, snaps=0, applied=0, line="", place="auto", w=2000., miss=0, cal=None)
rnd = random.Random(3)


def counts(place, w):
    f = [0] * 4
    if place:
        x, y = place
        f = [x*y, (1-x)*y, x*(1-y), (1-x)*(1-y)]
        if stiff:
            f = [.25 + .5*(sx*(x-.5) + sy*(y-.5)) for sx, sy in ((1, 1), (-1, 1), (1, -1), (-1, -1))]
    c = [Z[k] + w*f[k]/G[k] + rnd.gauss(0, 4) for k in range(4)]
    if swap:
        c[1], c[2] = c[2], c[1]
    return c


class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def out(self, body, kind="application/json", code=200):
        self.send_response(code); self.send_header("Content-Type", kind); self.send_header("Content-Length", str(len(body)))
        self.end_headers(); self.wfile.write(body)

    def do_GET(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        if u.path == "/calibrate": return self.out(PAGE.read_bytes(), "text/html")
        if u.path == "/sim":
            for k, v in q.items(): st[k] = type(st[k])(v[0]) if k != "cal" else None
            return self.out(b"{}")
        kg = None
        if st["cal"]:
            t, coef, tare = st["cal"]
            p = None if st["place"] in ("auto", "off") else tuple(map(float, st["place"].split(",")))
            kg = (sum(a*b for a, b in zip(t, counts(p, st["w"]))) - tare) / coef
        self.out(json.dumps(dict(up=int((time.time()-st["t0"])*1000), snaps=st["snaps"], applied=st["applied"], miss=st["miss"],
                 kg=kg, cal=dict(coef=st["cal"][1] if st["cal"] else 1), line=st["line"])).encode())

    def do_POST(self):
        u = urlparse(self.path); q = {k: float(v[0]) for k, v in parse_qs(u.query).items()}
        if u.path == "/calibrate/apply":
            st["cal"] = ([q[f"t{i}"] for i in range(1, 5)], q["coef"], q["tare"]); st["applied"] += 1
        else:
            n = st.setdefault("step", 0)
            place = SPOTS[min(n, 12)] if st["place"] == "auto" else None if st["place"] == "off" else tuple(map(float, st["place"].split(",")))
            if st["place"] == "auto": st["step"] = n + 1

            def done():
                c = counts(place, st["w"])
                st["line"] = "QUADCAL w=%.1f n=50 c=%s sd=4.0,4.1,3.9,4.2" % (q["w"], ",".join(f"{v:.1f}" for v in c))
                st["snaps"] += 1
            threading.Timer(.6, done).start()
        self.out(b"")


port = next((int(a) for a in sys.argv[1:] if a.isdigit()), 8765)
ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
