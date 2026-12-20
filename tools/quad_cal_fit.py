#!/usr/bin/env python3
"""Fit the four corner-cell trims from Corner Snapshot lines.

Each Corner Snapshot logs one line (also shown in the Corner Snapshot text
sensor):

    QUADCAL w=2000.0 n=50 c=81234.5,-20311.0,79001.2,80100.9 sd=3.1,2.9,3.4,3.0

w is the Snapshot Weight in grams (0 = empty scale), c the mean counts of
cells 1-4. Take an empty snapshot first, then the known weight at 8-10
places (each corner, the middle of each edge, the centre), with an empty one
now and then (each loaded snapshot is measured against the empty ones before
and after it, which takes out slow drift).

The fit: weight = g1*d1 + g2*d2 + g3*d3 + g4*d4 over all loaded snapshots
(d = counts above empty), least squares. Trims are the gains scaled to
average 1 (by size; a cell wired backwards gets a negative trim). Enter them
as Cell 1-4 Trim, then Calibrate Scale again (empty, then a known weight).

    python3 tools/quad_cal_fit.py LOG_OR_TEXT_FILE...           # fit
    python3 tools/quad_cal_fit.py --trims 1.02,0.97,1.01,1.00 FILE   # check trims on new placements
    python3 tools/quad_cal_fit.py --selftest

Standard library only.
"""
import argparse
import random
import re
import sys

LINE = re.compile(
    r"QUADCAL w=(?P<w>-?[\d.]+) n=(?P<n>\d+) c=(?P<c>[-\d.,]+?)(?: sd=(?P<sd>[-\d.,]+))?(?:\s|$|\x1b)"
)


def parse(text):
    snaps = []
    for m in LINE.finditer(text):
        c = [float(v) for v in m["c"].split(",")]
        sd = [float(v) for v in m["sd"].split(",")] if m["sd"] else [float("nan")] * 4
        if len(c) != 4:
            continue
        snaps.append({"w": float(m["w"]), "n": int(m["n"]), "c": c, "sd": sd})
    return snaps


def deltas(snaps):
    """Loaded snapshots with counts above the empty scale (interpolated between empties)."""
    zeros = [i for i, s in enumerate(snaps) if s["w"] == 0]
    if not zeros:
        sys.exit("No empty snapshot (Snapshot Weight 0): take one first, and a few between placements.")
    out = []
    for i, s in enumerate(snaps):
        if s["w"] == 0:
            continue
        before = [z for z in zeros if z < i]
        after = [z for z in zeros if z > i]
        if before and after:
            a, b = before[-1], after[0]
            f = (i - a) / (b - a)
            base = [snaps[a]["c"][k] + f * (snaps[b]["c"][k] - snaps[a]["c"][k]) for k in range(4)]
        else:
            base = snaps[(before or after)[-1 if before else 0]]["c"]
        out.append({"i": i, "w": s["w"], "d": [s["c"][k] - base[k] for k in range(4)], "sd": s["sd"]})
    return out


def solve(rows, ws):
    """Least squares for g in rows @ g = ws (normal equations, partial pivoting). None if singular."""
    n = 4
    a = [[sum(r[i] * r[j] for r in rows) for j in range(n)] + [sum(r[i] * w for r, w in zip(rows, ws))] for i in range(n)]
    scale = max(abs(a[i][i]) for i in range(n)) or 1.0
    for col in range(n):
        p = max(range(col, n), key=lambda r: abs(a[r][col]))
        if abs(a[p][col]) < 1e-12 * scale:
            return None
        a[col], a[p] = a[p], a[col]
        for r in range(n):
            if r != col:
                f = a[r][col] / a[col][col]
                for k in range(col, n + 1):
                    a[r][k] -= f * a[col][k]
    return [a[i][n] / a[i][i] for i in range(n)]


def share(d):
    tot = sum(abs(x) for x in d) or 1.0
    return " ".join(f"{100 * abs(x) / tot:3.0f}" for x in d)


def report_errors(loaded, est, title):
    print(f"\n{title}")
    print("  #  weight g  estimate g   error g  error %   load share % (cells 1 2 3 4)")
    errs = []
    for s, e in zip(loaded, est):
        err = e - s["w"]
        errs.append(100 * err / s["w"])
        print(f"{s['i']:3d} {s['w']:9.1f} {e:11.1f} {err:9.1f} {errs[-1]:8.2f}   {share(s['d'])}")
    spread = max(errs) - min(errs)
    print(f"  spread (max - min error): {spread:.2f} %, worst {max(abs(e) for e in errs):.2f} %")
    return spread


def fit(snaps):
    loaded = deltas(snaps)
    if len(loaded) < 4:
        sys.exit(f"Need at least 4 loaded snapshots at different places, have {len(loaded)}.")
    if len(loaded) < 6:
        print(f"Note: only {len(loaded)} loaded snapshots; 8-10 give a check on the fit.")
    rows = [s["d"] for s in loaded]
    ws = [s["w"] for s in loaded]

    # Before: plain sum (trims 1), best single scale.
    plain = [sum(r) for r in rows]
    k = sum(w * p for w, p in zip(ws, plain)) / sum(p * p for p in plain)
    before = report_errors(loaded, [k * p for p in plain], "Plain sum of the four cells (all trims 1):")

    g = solve(rows, ws)
    if g is None:
        sys.exit("The placements don't tell the cells apart (too similar, or a cell never loaded): "
                 "put the weight near each corner too.")
    est = [sum(gi * di for gi, di in zip(g, r)) for r in rows]
    after = report_errors(loaded, est, "Fitted gains:")

    # Leave one out: how well does a fit without each placement predict it?
    if len(loaded) >= 6:
        loo = []
        for j in range(len(loaded)):
            gj = solve(rows[:j] + rows[j + 1:], ws[:j] + ws[j + 1:])
            if gj is not None:
                loo.append(100 * (sum(a * b for a, b in zip(gj, rows[j])) - ws[j]) / ws[j])
        if loo:
            print(f"\nLeave-one-out (each placement predicted by a fit without it): worst {max(abs(e) for e in loo):.2f} %")

    noisy = [s["i"] for s in loaded if any(sd > 0 and abs(g[k]) * sd > 2.0 for k, sd in enumerate(s["sd"]))]
    if noisy:
        print(f"\nNote: snapshots {noisy} were unsteady (a cell's SD over 2 g): retake them if they stand out above.")

    mean_g = sum(abs(x) for x in g) / 4
    trims = [x / mean_g for x in g]
    if any(t < 0 for t in trims):
        print("\nA negative trim means that cell's signal is wired the other way round (fine, the trim handles it).")
    print(f"\nPlain sum spread {before:.2f} % -> fitted {after:.2f} %.")
    print("\nSet these on the web page, then Calibrate Scale again (empty, then a known weight):")
    for i, t in enumerate(trims):
        print(f"  Cell {i + 1} Trim = {t:.4f}")
    print(f"\n(For reference: the trimmed sum is {1000 / mean_g:.1f} counts per kg, which Calibrate Scale will find for itself.)")
    print(f"--trims {','.join(f'{t:.4f}' for t in trims)}")
    return trims


def check(snaps, trims):
    loaded = deltas(snaps)
    if not loaded:
        sys.exit("No loaded snapshots.")
    s = [sum(t * d for t, d in zip(trims, x["d"])) for x in loaded]
    ws = [x["w"] for x in loaded]
    k = sum(w * v for w, v in zip(ws, s)) / sum(v * v for v in s)
    report_errors(loaded, [k * v for v in s], f"With trims {trims} (best single scale):")


def selftest():
    rnd = random.Random(1)
    true_g = [0.0102, 0.0094, -0.0099, 0.0105]  # g per count; cell 3 wired backwards
    zero = [81000.0, -12000.0, 50000.0, 23000.0]
    text, drift = [], 0.0

    def snap(w, x, y):  # x, y in 0..1 across the plate
        nonlocal drift
        drift += rnd.uniform(-5, 5)
        load = [w * (1 - x) * (1 - y), w * x * (1 - y), w * (1 - x) * y, w * x * y]
        c = [zero[k] + drift + load[k] / true_g[k] + rnd.gauss(0, 2) for k in range(4)]
        text.append(f"[I][quad_hx711]: QUADCAL w={w:.1f} n=50 c={','.join(f'{v:.1f}' for v in c)} sd=3.0,3.0,3.0,3.0")

    snap(0, 0, 0)
    for x, y in [(0.1, 0.1), (0.9, 0.1), (0.1, 0.9), (0.9, 0.9), (0.5, 0.5), (0.5, 0.1), (0.9, 0.5), (0.5, 0.9), (0.1, 0.5)]:
        snap(2000, x, y)
        snap(0, 0, 0)
    trims = fit(parse("\n".join(text)))
    mean_g = sum(abs(x) for x in true_g) / 4
    want = [x / mean_g for x in true_g]
    assert all(abs(a - b) < 0.005 for a, b in zip(trims, want)), (trims, want)
    print("\nSELFTEST OK (true trims " + ", ".join(f"{w:.4f}" for w in want) + ")")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="*", help="log files or text with QUADCAL lines ('-' = stdin)")
    ap.add_argument("--trims", help="check these trims (c1,c2,c3,c4) instead of fitting")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.files:
        ap.error("give a log file (or - for stdin)")
    text = "\n".join(sys.stdin.read() if f == "-" else open(f, encoding="utf-8", errors="replace").read() for f in a.files)
    snaps = parse(text)
    print(f"{len(snaps)} snapshots ({sum(1 for s in snaps if s['w'] == 0)} empty)")
    if a.trims:
        check(snaps, [float(v) for v in a.trims.split(",")])
    else:
        fit(snaps)


if __name__ == "__main__":
    main()
