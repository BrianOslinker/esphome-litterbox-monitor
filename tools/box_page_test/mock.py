#!/usr/bin/env python3
"""Serve /status with two pretend boxes: python3 tools/box_page_test/mock.py [port]

The mains box is at the port (8771), the battery box at the next one. GET /sim?key=json
sets any field of what the box says (/sim?kg=null, /sim?batt.pct=9), /sim?asleep=1 stops
the answers and /sim?reset=1 puts all back. A restart takes 6 s.
"""
import copy, json, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qsl, urlparse

PAGE = Path(__file__).resolve().parents[2] / "components/box_page/status.html"
MAINS = dict(name="Mains Litter Box", kg=4.12, calibrated=True, cat=False, box_state="normal", lid_off=False, visit=False, held=0,
             problem=False, unstable=False, cal_at=1794200000, drift=-3, wobble=42, wobble_max=100, rssi=-61, broker=True, pending=0,
             clock=True, fw="0123abcd", uptime=518400, reset="Software Reset")
BATTERY = dict(MAINS, name="Battery Litter Box", kg=4.63, drift=-8, wobble=38, fw="89ef4567", miss=0, cal="/calibrate",
               batt=dict(pct=82, v=4.05, rate=-0.2, charging="no", age=120, sleep="Awake: maintenance, 4 min left", left=4))


def serve(port, facts):
    box = dict(now=copy.deepcopy(facts), boot=time.time() - facts["uptime"], down=0, posts=[])

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a): pass

        def out(self, body, kind="application/json", code=200):
            self.send_response(code); self.send_header("Content-Type", kind); self.send_header("Content-Length", str(len(body)))
            self.end_headers(); self.wfile.write(body)

        def do_GET(self):
            u = urlparse(self.path); q = dict(parse_qsl(u.query))
            if u.path == "/sim":
                for k, v in q.items():
                    if k == "reset": box.update(now=copy.deepcopy(facts), down=0, boot=time.time() - facts["uptime"], posts=[])
                    elif k == "asleep": box["down"] = time.time() + 1e6 if v != "0" else 0
                    else:
                        *path, last = k.split("."); d = box["now"]
                        for x in path: d = d[x]
                        d[last] = json.loads(v)
                return self.out(json.dumps(box["posts"]).encode())
            if time.time() < box["down"]: return self.connection.close()
            if u.path == "/" and "all" not in q:
                self.send_response(302); self.send_header("Location", "/status"); self.end_headers(); return
            if u.path == "/status": return self.out(PAGE.read_bytes(), "text/html")
            if u.path == "/status/state":
                return self.out(json.dumps(dict(box["now"], uptime=int(time.time() - box["boot"]))).encode())
            self.out(f"Here the box shows {self.path}".encode(), "text/plain", 200 if u.path in ("/", "/calibrate") else 404)

        def do_POST(self):
            if time.time() < box["down"]: return self.connection.close()
            box["posts"].append(self.path)
            if self.path == "/status/restart": box.update(down=time.time() + 6, boot=time.time() + 5)
            elif self.path == "/status/awake" and "batt" in facts: box["now"]["batt"]["left"] = 10
            else: return self.out(b"", code=404)
            self.out(b"")

    return ThreadingHTTPServer(("127.0.0.1", port), H)


port = int(sys.argv[1]) if len(sys.argv) > 1 else 8771
threading.Thread(target=serve(port + 1, BATTERY).serve_forever, daemon=True).start()
serve(port, MAINS).serve_forever()
