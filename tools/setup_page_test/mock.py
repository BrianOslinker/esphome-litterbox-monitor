#!/usr/bin/env python3
"""Serve /setup with a pretend box: python3 tools/setup_page_test/mock.py [port] [--fast]

The port is 8781. A measurement takes 5 s, with --fast 0.5 s. GET /sim?key=json sets:
  load=2000     grams on the plate          noweight=true  the counts don't follow the load
  corner=4      where the load stands: 1 front left, 2 front right, 3 back left, 4 back right, 0 the middle
  errors=[0,0,0,-34]  grams the scale reads wrong with the load at each of those corners; all 0 at the start
  moving=true   it never stands still       reversed=true  the counts go down with weight
  silent=true   no reading                  known=false    never calibrated
  visit=true    a cat is in the box         weights=false  a build without the weights part
  doubt=true    a hold once timed out       held=false     the hold was left too long
  flash=false   nothing gets into flash: `saved` doesn't rise
and does: restart=1 (the box restarts), recal=1 (calibrated by another route),
lost=1 (the next save is stored, its answer never arrives), reset=1 (all as at the start).
The answer lists the POSTs so far.
"""
import json, math, random, re, struct, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qsl, urlparse

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "components/setup_page"))
import pack  # noqa: E402: the box's own packing

ARGS = [a for a in sys.argv[1:] if a != "--fast"]
FAST = "--fast" in sys.argv
CAPTURE_S, FINISH_S, SYNC_S = (0.5, 0.2, 0.2) if FAST else (5.0, 1.0, 1.5)
HOLD_S = 14 * 60
EMPTY_AT, PER_G = 81000.0, 20.01  # the pretend cell
ANSWERS = ("ok", "visit", "away", "lid", "moving", "changed")


def fresh():
    return dict(load=4120.0, corner=0, errors=[0, 0, 0, 0], moving=False, silent=False, noweight=False, reversed=False, known=True, visit=False,
                weights=True, flash=True, doubt=False, held=False, lost=False,
                boot=random.getrandbits(32), started=time.time(), gen=0, saved=0, cal=(80990.0, 20010.0),
                box_g=1690, lid_g=491, cats=[dict(slot=0, name="Cat 1", kg=5.4), dict(slot=1, name="Cat 2", kg=7.2)],
                waiting={}, answer="ok", diff_g=0.0, finish=None, capture=None, running=None, captures=0, sync_at=None,
                touched=0.0, level=0.0, first=False, posts=[])


box = fresh()
lock = threading.Lock()


def counts():
    load = 0 if box["noweight"] else box["load"]
    if load and box["corner"]:
        load += box["errors"][box["corner"] - 1]
    return EMPTY_AT + (-load if box["reversed"] else load) * PER_G


def plate_kg():
    zero, per_kg = box["cal"]
    return (counts() - zero) / per_kg if box["known"] and not box["silent"] else None


def present():
    kg = plate_kg()
    return kg is not None and kg * 1000 >= (box["box_g"] * 0.5 if box["box_g"] else 100)


def tick():
    """What the box does by itself between requests."""
    now = time.time()
    if box["held"] and now - box["touched"] >= HOLD_S:
        box["held"] = False
    run = box["running"]
    if run:
        run["failed"] |= box["silent"]
        if now >= run["end"]:
            ok, sd = not run["failed"], 200.0 if box["moving"] else 4.1
            box["capture"] = dict(id=run["id"], n=50 if ok else 0, ok=ok,
                                  mean=[round(counts() + random.uniform(-2, 2), 1) if ok else None],
                                  sd=[sd if ok else None])
            box["running"] = None
    if box["finish"] and now >= box["finish"][0]:
        finish(box["finish"][1])
        box["finish"] = None
    if box["sync_at"] is not None:
        if box["visit"]:
            box["sync_at"] = now + SYNC_S
        elif now >= box["sync_at"]:
            box["sync_at"], box["saved"] = None, box["saved"] + box["flash"]
    if not box["visit"]:  # a cat's weight given during a visit is stored after it
        for cat in box["cats"]:
            cat["kg"] = box["waiting"].pop(cat["slot"], cat["kg"])


def finish(sure):
    if not box["held"]:
        box["answer"] = "ok"
        return
    kg = plate_kg()
    delta = 0.0 if kg is None else kg * 1000 - box["level"]
    lid = box["lid_g"] and abs(delta + box["lid_g"]) <= 30
    same = abs(delta) <= 20
    if box["known"] and not box["silent"] and not present():
        answer = "away"
    elif box["moving"] or box["silent"]:
        answer = "moving"
    elif lid and not box["first"] and not box["doubt"]:
        answer = "lid"
    elif (not same or box["doubt"]) and not box["first"] and not sure:
        answer = "changed"
    else:
        answer, box["held"], box["doubt"] = "ok", False, False
    box["answer"], box["diff_g"] = answer, delta


def state():
    kg = plate_kg()
    out = dict(boot=box["boot"], gen=box["gen"], up=int(time.time() - box["started"]), cells=1, held=box["held"],
               answer="wait" if box["finish"] else box["answer"])
    if out["answer"] == "changed":
        out["diff_g"] = round(box["diff_g"])
    zero, per_kg = box["cal"] if box["known"] else (0.0, 1.0)
    out.update(capture=box["capture"], measuring=box["running"] is not None, kg=None if kg is None else round(kg, 3),
               saved=box["saved"], doubt=box["doubt"], cal=dict(zero=zero, per_kg=per_kg), known=box["known"])
    if box["weights"]:
        out.update(box_g=box["box_g"], lid_g=box["lid_g"], cats=box["cats"])
    return out


def number(text):
    """As setup_logic.h parses it: None unless the whole text is a number a float holds."""
    if not re.fullmatch(r"[0-9.+\-eE]+", text):
        return None
    try:
        v = float(text)
    except ValueError:
        return None
    return v if math.isfinite(v) and abs(v) <= 3.4028235e38 else None


def count(text):
    return int(text) if re.fullmatch(r"[0-9]+", text) and int(text) < 2 ** 32 else None


def stored(v, digits):
    """As the box keeps and reports it: a 32-bit float, printed with this many digits."""
    return float(f"%.{digits}g" % struct.unpack("f", struct.pack("f", v))[0])


def saving():
    box["sync_at"] = time.time() + SYNC_S


def post(path, q):
    """The status; an accepted request is carried out at once."""
    arg = lambda name: q.get(name, "")
    busy = box["finish"] is not None
    if path == "/setup/start":
        if busy:
            return 409
        if box["visit"] and not box["held"]:
            box["answer"] = "visit"
        else:
            if not box["held"]:
                kg = plate_kg()
                box.update(held=True, first=not box["known"], level=0.0 if kg is None else kg * 1000)
            box["answer"] = "ok"
    elif path == "/setup/finish":
        if arg("sure") not in ("0", "1"):
            return 400
        if busy:
            return 409
        box["finish"] = (time.time() + FINISH_S, arg("sure") == "1")
    elif path == "/setup/measure":
        if not box["held"]:
            return 409
        box["captures"] += 1
        box["running"] = dict(id=box["captures"], end=time.time() + CAPTURE_S, failed=False)
    elif path == "/setup/save":
        zero, per_kg, boot, gen = number(arg("zero")), number(arg("per_kg")), count(arg("boot")), count(arg("gen"))
        if None in (zero, per_kg, boot, gen):
            return 400
        if boot != box["boot"] or gen != box["gen"] or not box["held"] or busy:
            return 409
        if abs(per_kg) < 1000:
            return 400
        box["first"] |= not box["known"]
        box.update(cal=(stored(zero, 9), stored(per_kg, 9)), known=True, gen=box["gen"] + 1)
        saving()
    elif path in ("/setup/box", "/setup/lid", "/setup/cat") and not box["weights"]:
        return 404
    elif path == "/setup/box":
        g, measured = number(arg("g")), arg("measured")
        if g is None or measured not in ("0", "1") or not 500 <= g <= 5000:
            return 400
        if not box["held"] or busy:
            return 409
        if measured == "1":
            if box["moving"] or plate_kg() is None or abs(plate_kg() * 1000 - g) > 150:
                return 409
            box.update(first=True, level=plate_kg() * 1000)
        box["box_g"] = stored(g, 7)
        saving()
    elif path == "/setup/lid":
        g = number(arg("g"))
        if g is None or not (g == 0 or 20 <= g <= 2000):
            return 400
        box["lid_g"] = stored(g, 7)
        saving()
    elif path == "/setup/cat":
        slot, kg = count(arg("slot")), number(arg("kg"))
        if slot is None or slot >= 5 or kg is None or not (kg == 0 or 1 <= kg <= 20):
            return 400
        box["waiting"][slot] = kg
        saving()
    else:
        return 404
    box["touched"] = time.time()
    return 200


def sim(q):
    global box
    for key, value in q.items():
        if key == "reset":
            box = fresh()
        elif key == "restart":
            box.update(boot=random.getrandbits(32), started=time.time(), held=False, saved=0, answer="ok",
                       capture=None, running=None, captures=0, finish=None, sync_at=None, waiting={})
        elif key == "recal":
            box.update(cal=(box["cal"][0] + 100, box["cal"][1] + 100), known=True, gen=box["gen"] + 1)
        else:
            assert key in box, key
            box[key] = json.loads(value)
            if key == "held":
                box["touched"] = time.time()


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def out(self, body=b"", kind="application/json", code=200, location=None):
        self.send_response(code)
        if location:
            self.send_header("Location", location)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urlparse(self.path)
        q = dict(parse_qsl(u.query, keep_blank_values=True))
        with lock:
            tick()
            if u.path == "/sim":
                sim(q)
                return self.out(json.dumps(box["posts"]).encode())
            if u.path == "/calibrate":
                return self.out(code=302, location="/setup")
            if u.path in ("/setup", "/setup/"):
                return self.out(pack.page_source(box["weights"]), "text/html")
            if u.path == "/setup/state":
                if q.get("here") == "1":
                    box["touched"] = time.time()
                return self.out(json.dumps(state()).encode())
        self.out(code=404)

    def do_POST(self):
        u = urlparse(self.path)
        with lock:
            tick()
            box["posts"].append(self.path)
            code = post(u.path, dict(parse_qsl(u.query, keep_blank_values=True)))
            if u.path == "/setup/save" and code == 200 and box["lost"]:
                box["lost"] = False
                self.close_connection = True
                return
        self.out(code=code)


ThreadingHTTPServer(("127.0.0.1", int(ARGS[0]) if ARGS else 8781), H).serve_forever()
