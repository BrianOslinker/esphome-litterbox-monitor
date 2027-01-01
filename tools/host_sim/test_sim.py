#!/usr/bin/env python3
"""Scenarios played through the real YAML scripts. See README.md.

    PATH="<esphome>/python/bin:$PATH" python3 tools/host_sim/test_sim.py [NAME...] [--no-build]
"""
import json
import math
import os
import subprocess
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import make_sim

OUT = make_sim.REPO / ".esphome" / "host_sim"
EXE = OUT / ".esphome/build/litterbox/.pioenvs/litterbox/program"

QUIET = "20 4000\n"  # the box as it was left: tare 4000 g, 3 visits, 90 g waste
CAT_IN = "15 9460 60\n20 9460 3\n10 9460 60\n"  # digs, holds still, covers


class Run:
    def __init__(self, scenario, reset="software", end="power", prefs=None, **env_extra):
        self.dir = prefs or tempfile.mkdtemp()
        f = Path(self.dir) / "scenario.txt"
        f.write_text(scenario)
        env = dict(os.environ, SIM_SCENARIO=str(f), SIM_RESET=reset, SIM_END=end, ESPHOME_PREFDIR=self.dir, **env_extra)
        if prefs is None:
            env["SIM_FIRST"] = "1"
        p = subprocess.run([str(EXE)], env=env, capture_output=True, text=True, timeout=60)
        self.log = p.stdout
        self.states, self.records, self.held = [], [], []
        self.pubs = []  # (time, last part of the topic, message)
        self.pages = []  # (time, what the box's own page is given)
        self.flags = set()  # (last part of the topic, QoS, retained)
        for ln in p.stdout.splitlines():
            if ln.startswith("SIM "):
                self.states.append(json.loads(ln[4:].replace(":nan", ":NaN").replace("[nan", "[NaN").replace(",nan", ",NaN")))
            elif ln.startswith("REC "):
                self.records.append(json.loads(ln[4:]))
            elif ln.startswith("PUB "):
                _, t, topic, qos, retain, text = ln.split(" ", 5)
                self.flags.add((topic.split("/")[-1], int(qos), int(retain)))
                self.pubs.append((float(t), topic.split("/")[-1], json.loads(text)))
            elif ln.startswith("PAGE "):
                _, t, text = ln.split(" ", 2)
                self.pages.append((float(t), json.loads(text)))
            elif ln.startswith("HELD "):
                self.held.append(int(ln[5:]))

    def at(self, t):
        return [s for s in self.states if s["t"] <= t][-1]

    @property
    def end(self):
        return self.states[-1]


class SimTest(unittest.TestCase):
    def near(self, a, b, tol=6):
        self.assertAlmostEqual(a, b, delta=tol)

    def logged(self, r, text):
        self.assertTrue(text in r.log, text)

    def totals_unknown(self, s):
        self.assertTrue(math.isnan(s["visits"]) and math.isnan(s["waste"]), s)


class Clock(SimTest):
    def test_visit_without_a_clock_is_held(self):
        story = QUIET + CAT_IN + "60 4030\n"
        known, r = Run(story), Run(story, SIM_NO_CLOCK="1")
        self.assertEqual((known.held, len(r.held)), ([], 1))
        self.near(r.held[0], known.records[-1]["duration"], 1)
        self.assertEqual((r.end["visits"], r.end["open"], r.end["type"]), (4, 0, "defecation"))
        self.near(r.end["waste"], 120)


class Messages(SimTest):
    @staticmethod
    def of(run, topic):
        return [(t, m) for t, name, m in run.pubs if name == topic]

    def test_check_in_offers_the_calibration_page(self):
        stats = self.of(Run(QUIET), "stats")
        self.assertIs(stats[-1][1]["cal_page"], True)  # Pet Assistant links to /calibrate only then

    def test_live_and_stats(self):
        r = Run(QUIET + CAT_IN + "60 4030\n")
        live, stats = self.of(r, "live"), self.of(r, "stats")
        self.near(len(live), 125, 4)  # one a second
        cat = [m for t, m in live if 25 < t < 45]
        self.assertTrue(cat and all(m["cat_inside"] and m["litter_kg"] is None for m in cat), cat[:3])
        self.assertAlmostEqual(cat[0]["kg"], 9.46, delta=0.3)
        rest = [m for t, m in live if t > 110]
        self.assertTrue(all(not m["cat_inside"] and m["box_state"] == "normal" for m in rest), rest[:3])
        # 4030 g less the box (1680) and 120 g of waste.
        self.assertAlmostEqual(rest[-1]["litter_kg"], 2.23, delta=0.02)
        self.near(live[-1][1]["kg"] * 1000, 4030)
        self.assertTrue(stats[0][0] < 3)
        first, last = stats[0][1], stats[-1][1]
        self.assertEqual((first["power"], first["kind"], last["visits_since_clean"]), ("mains", "litterbox", 4))
        self.assertIsNone(first["measured_box_g"])
        self.assertEqual(first["chip_temp_c"], 38.5)
        self.assertEqual((first["auto_box_weight"], first["auto_full_litter"]), (False, False))
        self.assertIn("litter_added_g", first)
        self.near(rest[-1]["tared_g"], 0, 5)
        self.near(cat[0]["tared_g"], 5460, 300)
        self.near(last["waste_g"], 120)
        ended = next(s["t"] for s in r.states if s["t"] > 50 and not s["open"])
        heard = next(t for t, m in stats if m["visits_since_clean"] == 4)
        self.assertLess(heard - ended, 3)

    def test_only_visits_ask_for_confirmation(self):
        self.assertEqual(Run(QUIET).flags, {("live", 0, 0), ("stats", 0, 1)})

    def test_no_live_while_a_visit_is_sent(self):
        r = Run(QUIET, SIM_SENDING="1")
        self.assertEqual((self.of(r, "live"), len(self.of(r, "stats")) > 0), ([], True))

    def test_no_litter_weight_with_the_lid_off(self):
        r = Run(QUIET + "2 6000 300\n30 3509\n")
        off = [m for t, m in self.of(r, "live") if 30 < t < 50]
        self.assertTrue(off and all(m["litter_kg"] is None for m in off), off[:3])

    def test_silent_scale(self):
        r = Run(QUIET + "10 9460 60\n40 silent\n")
        live, stats = self.of(r, "live"), self.of(r, "stats")
        self.assertEqual((live[-1][1]["kg"], live[-1][1]["cat_inside"]), (None, False))
        self.assertEqual((stats[-1][1]["scale_problem"], stats[-1][1]["scale_kg"]), (True, None))


def order(topic, **values):
    return f"order {topic} {json.dumps(values)}\n"


class Page(SimTest):
    """The box's own page, /status"""

    def test_page_works_without_the_broker(self):
        r = Run(QUIET + CAT_IN + "60 4030\n", SIM_OFFLINE="1")
        self.assertEqual(r.pubs, [])
        self.near(len(r.pages), 125, 4)  # one a second
        cat = [m for t, m in r.pages if 30 < t < 45]
        self.assertTrue(cat and all(m["cat"] and m["visit"] for m in cat), cat[:2])
        last = r.pages[-1][1]
        self.assertEqual({k: last[k] for k in ("cat", "visit", "box_state", "calibrated", "broker", "problem")},
                         dict(cat=False, visit=False, box_state="normal", calibrated=True, broker=False, problem=False))
        self.near(last["kg"] * 1000, 4030)

    def test_page_with_a_silent_scale(self):
        last = Run(QUIET + "40 silent\n").pages[-1][1]
        self.assertEqual((last["kg"], last["problem"], last["broker"], last["rssi"]), (None, True, True, -60))

    def test_page_without_wifi(self):
        last = Run(QUIET, SIM_OFFLINE="1", SIM_HELD="2").pages[-1][1]
        self.assertEqual((last["rssi"], last["held"]), (None, 2))

    def test_page_with_the_lid_off(self):
        self.assertTrue(Run(QUIET + "2 6000 300\n30 3509\n").pages[-1][1]["lid_off"])

    def test_page_before_calibrating(self):
        last = Run(QUIET, SIM_COEF="1").pages[-1][1]
        self.assertEqual((last["kg"], last["calibrated"]), (None, False))


class Orders(SimTest):
    """Pet Assistant's orders over MQTT"""
    SCOOP = order("clean", id="000000c1", do="scoop", visits=3, waste_g=90)

    @staticmethod
    def said(run):
        return Messages.of(run, "stats")[-1][1]

    def says(self, run, **values):
        said = self.said(run)
        self.assertEqual({k: said[k] for k in values}, values)

    def test_all_settings(self):
        new = dict(litter_full_kg=4.6, deep_clean_days=14, cat1_kg=5.2, cat2_kg=7.0, box_g=1700, lid_g=500)
        r = Run(QUIET + order("settings", id="0000000a", **new) + QUIET)
        self.says(r, set_id="0000000a", set_result="applied", **new)
        self.near(r.end["litter"] * 1000, 1980)  # the box weighs 20 g more, so its litter less

    def test_one_bad_value_refuses_all(self):
        r = Run(QUIET + order("settings", id="0000000a", litter_full_kg=4.6, cat1_kg=5400) + QUIET)
        self.says(r, set_id="0000000a", set_result="refused", litter_full_kg=2.5, cat1_kg=5.4)

    def test_weight_during_that_cats_visit(self):
        r = Run(QUIET + "15 9460 60\n" + order("settings", id="0000000a", cat1_kg=5.2) + "20 9460 3\n10 9460 60\n90 4030\n")
        self.assertEqual(r.end["visits"], 4)
        for s in r.states:
            if s["open"]:
                self.assertAlmostEqual(s["kg"][0], 5.4, places=2)
        self.says(r, set_result="applied", cat1_kg=5.2)

    def test_after_a_power_cut_the_totals_come_first(self):
        r = Run(order("settings", id="0000000a", box_g=1700) + "30 4008\n", reset="power")
        self.says(r, set_result="applied", box_g=1700)
        self.near(r.end["litter"] * 1000, 1980)

    def test_nothing_waiting(self):
        r = Run(QUIET + "order settings\norder clean\n" + QUIET)
        self.says(r, set_id=None, clean_id=None, visits_since_clean=3)

    def test_settings_taken_back_or_replaced_while_waiting(self):
        first = order("settings", id="0000000a", cat1_kg=5.2)
        back = Run(QUIET + "15 9460 60\n" + first + "20 9460 3\norder settings\n90 4030\n")
        self.says(back, set_id=None)
        self.assertGreater(self.said(back)["cat1_kg"], 5.3)
        new = Run(QUIET + "15 9460 60\n" + first + "20 9460 3\n" + order("settings", id="0000000b", cat2_kg=7.0) + "90 4030\n")
        self.says(new, set_id="0000000b", cat2_kg=7.0)
        self.assertGreater(self.said(new)["cat1_kg"], 5.3)

    def test_the_same_again(self):
        """The broker sends a kept order at every connection."""
        r = Run(QUIET + self.SCOOP + QUIET + self.SCOOP + QUIET, end="restart")
        self.says(r, clean_id="000000c1", clean_result="applied", visits_since_clean=0)
        again = Run(self.SCOOP + QUIET + CAT_IN + "60 4030\n", prefs=r.dir)
        self.says(again, clean_id="000000c1", clean_result="applied", visits_since_clean=1)

    def test_scoop(self):
        r = Run(QUIET + "10 4015\n" + self.SCOOP + "20 4015\n")
        self.says(r, clean_result="applied", waste_g=0, visits_since_clean=0)
        self.near(r.end["tare_g"], 4015, 3)

    def test_scoop_with_a_cat_inside(self):
        r = Run(QUIET + "15 9460 60\n" + self.SCOOP + "20 9460 3\n10 9460 60\n90 4030\n")
        self.says(r, clean_result="changed", visits_since_clean=4)
        self.near(r.end["waste"], 120)

    def test_taken_back_while_the_box_was_offline(self):
        """The broker then sends nothing: the message is simply gone."""
        settings = order("settings", id="0000000a", cat1_kg=5.2)
        away = QUIET + "15 9460 60\n" + settings + self.SCOOP + "20 9460 3\n" + "order reconnect\n%s10 9460 60\n90 4000\n"
        r = Run(away % "")
        self.says(r, set_id=None, clean_id=None)
        self.says(Run(away % (settings + self.SCOOP)), set_id="0000000a", clean_id="000000c1")

    LOW = QUIET + CAT_IN + "200 3000\n" + SCOOP

    def test_scoop_waits_while_the_scale_reads_low(self):
        """Part of the box is held up: 3000 g is not its weight."""
        r = Run(self.LOW + "60 3000\n200 4000\n")
        self.assertTrue(all(s["visits"] == 3 for s in r.states if s["t"] < 320))
        # Coming back up is no refill.
        self.assertEqual({s["litter"] for s in r.states if s["visits"] == 3}, {2.0})
        self.assertEqual(r.end["full"], 2.5)
        self.says(r, clean_id="000000c1", clean_result="applied")
        self.near(r.end["litter"] * 1000, 2320)

    def test_scoop_when_it_stays_low(self):
        r = Run(self.LOW + "2000 3000\n")
        self.says(r, clean_id="000000c1", clean_result="applied")

    def test_scoop_during_scale_problem(self):
        story = QUIET + "20 silent\n" + self.SCOOP + "20 silent\n%s400 4000\n"  # the event that looks at what changed comes first
        r = Run(story % "")
        self.assertTrue(all(s["visits"] == 3 for s in r.states if 25 < s["t"] < 59))
        self.says(r, clean_result="applied", visits_since_clean=0)
        self.says(Run(story % "order clean\n"), clean_id=None, visits_since_clean=3)

    def test_deep_clean(self):
        at = int(time.time()) - 3600
        r = Run(QUIET + order("settings", id="0000000a", deep_clean_days=14) + "5 4000\n"
                + order("clean", id="000000d1", do="deep_clean", at=at) + QUIET, end="restart")
        self.says(r, clean_id="000000d1", clean_result="applied", deep_clean_due=at + 14 * 86400)
        older = Run(QUIET + order("clean", id="000000d2", do="deep_clean", at=at - 86400) + QUIET, prefs=r.dir)
        self.says(older, clean_id="000000d2", clean_result="changed", deep_clean_due=at + 14 * 86400)


class Normal(SimTest):
    def test_visit(self):
        r = Run(QUIET + CAT_IN + "60 4030\n")
        self.assertEqual((r.end["visits"], r.end["open"], r.end["type"]), (4, 0, "defecation"))
        self.near(r.end["waste"], 120)
        self.near(r.end["tare_g"], 4030)

    def test_scoop(self):
        r = Run(QUIET + "40 3700 80\n60 3850\n")
        self.assertEqual((r.end["visits"], r.end["waste"]), (0, 0))

    @staticmethod
    def dug(end_g, hands_s=30):
        """Lid off, hands in the litter, lid pressed on again."""
        return Run(QUIET + f"5 3509\n{hands_s} 3520 60\n4 {3509 + end_g}\n2 6000 300\n150 {4000 + end_g}\n")

    def test_small_scoop(self):
        """15 g came out and the scoop was missed"""
        r = self.dug(-15)
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 0, 0))
        self.assertEqual(r.records[0]["box"]["kind"], "scoop")
        self.near(r.end["tare_g"], 3985, 3)

    def test_nothing_scooped(self):
        for end_g, hands_s in ((3, 30), (-2, 30), (-15, 8)):  # looked through, wandered, a quick look
            r = self.dug(end_g, hands_s)
            self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 3, 90), (end_g, hands_s))


    def test_deep_clean_keeps_empty_box_weight(self):
        """A box that comes back 60 g heavier (wet or with litter stuck) doesn't shift Empty Box Weight."""
        r = Run(QUIET + "3 2000 800\n20 0\n5 1500 300\n20 1740\n10 4000 60\n60 4060\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (0, 0, 0))
        self.assertEqual(Messages.of(r, "stats")[-1][1]["box_g"], 1680)
        self.near(Messages.of(r, "stats")[-1][1]["measured_box_g"], 1740)
        self.near(Messages.of(r, "stats")[-1][1]["litter_added_g"], 2320, 5)
        self.near(r.end["litter"], 2.38, 0.01)
        self.assertIn("deep_clean", [x["box"]["kind"] for x in r.records])

    def test_deep_clean_auto_updates_when_enabled(self):
        r = Run(QUIET + order("settings", id="0000000a", auto_box_weight=True) + "5 4000\n"
                + "3 2000 800\n20 0\n5 1500 300\n20 1740\n10 4000 60\n60 4060\n")
        last = Messages.of(r, "stats")[-1][1]
        self.assertEqual((last["auto_box_weight"], last["set_result"]), (True, "applied"))
        self.near(last["box_g"], 1740, 2)
        self.near(r.end["litter"], 2.32, 0.01)


class BoxPutBack(SimTest):
    CAT_SOON = "3 4000\n" + CAT_IN + "60 4030\n"

    def counted(self, away):
        r = Run(QUIET + away + self.CAT_SOON)
        self.assertEqual((r.records[-1]["box"]["kind"], r.records[-1]["visit"]["cat"]), ("none", 0))
        self.assertEqual((r.end["daily"], r.end["visits"], r.end["open"]), ([1, 0], 4, 0))
        self.near(r.end["waste"], 120)

    def test_cat_gets_in_right_after(self):
        self.counted("10 0\n")

    def test_cat_gets_in_right_after_the_monitor_was_moved(self):
        self.counted("10 -3000\n")

    def test_no_cat(self):
        r = Run(QUIET + "10 0\n60 4000\n")
        self.assertEqual((r.records[-1]["box"]["kind"], r.end["visits"], r.end["waste"]), ("lifted", 3, 90))


class Lid(SimTest):
    """Lid taken off, box moved off the plate, and returned with the lid back on or still off."""

    LID_OFF = "2 6000 300\n20 3509\n"
    LIFT_OFF = "20 0\n"
    LIFT_OFF_LONG = "180 0\n"
    PUT_BACK_WITH_LID = "5 1500 300\n60 4000\n"
    PUT_BACK_SCOOPED_WITH_LID = "5 1500 300\n60 3850\n"
    PUT_BACK_NO_LID = "5 1500 300\n60 3509\n"

    def test_lid_off_box_off_back_with_lid_on(self):
        r = Run(QUIET + self.LID_OFF + self.LIFT_OFF + self.PUT_BACK_WITH_LID)
        self.assertFalse(r.pages[-1][1]["lid_off"])
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (3, 90, 0))
        self.near(r.end["litter"], 2.0, 0.02)
        self.near(r.end["tare_g"], 4000)

    def test_lid_off_box_off_back_with_lid_then_lid_lifted(self):
        r = Run(QUIET + self.LID_OFF + self.LIFT_OFF + self.PUT_BACK_WITH_LID + "2 6000 300\n300 3509\n")
        self.assertTrue(r.pages[-1][1]["lid_off"])
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (3, 90, 0))
        self.near(r.end["litter"], 2.0, 0.02)
        self.near(r.end["tare_g"], 3509)

    def test_lid_off_box_off_back_with_lid_after_event_ended(self):
        r = Run(QUIET + self.LID_OFF + self.LIFT_OFF_LONG + self.PUT_BACK_WITH_LID)
        self.assertFalse(r.pages[-1][1]["lid_off"])
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (3, 90, 0))
        self.near(r.end["litter"], 2.0, 0.02)
        self.near(r.end["tare_g"], 4000)

    def test_lid_off_box_off_scooped_back_with_lid_on(self):
        r = Run(QUIET + self.LID_OFF + self.LIFT_OFF + self.PUT_BACK_SCOOPED_WITH_LID)
        self.assertFalse(r.pages[-1][1]["lid_off"])
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (0, 0, 0))
        self.near(r.end["litter"], 2.17, 0.02)
        self.near(r.end["tare_g"], 3850)

    def test_lid_off_box_off_back_without_lid(self):
        r = Run(QUIET + self.LID_OFF + self.LIFT_OFF + self.PUT_BACK_NO_LID)
        self.assertTrue(r.pages[-1][1]["lid_off"])
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (3, 90, 0))
        self.near(r.end["litter"], 2.0, 0.02)
        self.near(r.end["tare_g"], 3509)


class StoredWeight(SimTest):
    """analyzer6: the weight a cat is known by, 5.4 kg"""

    @staticmethod
    def cat(g):
        return f"15 {4000 + g} 60\n20 {4000 + g} 3\n10 {4000 + g} 60\n90 4000\n"

    def test_half_out_is_not_its_weight(self):
        r = Run(QUIET + "8 9400 40\n40 8600 40\n90 4000\n" + self.cat(5400))
        self.assertEqual([x["visit"]["cat"] for x in r.records], [0, 0])
        self.assertEqual(r.end["daily"], [2, 0])
        self.near(r.end["kg"][0] * 1000, 5400, 15)

    def test_real_change_is_kept(self):
        for g in (5000, 5800):
            self.near(Run(QUIET + self.cat(g)).end["kg"][0] * 1000, g, 15)


class Silent(SimTest):
    """yaml3 control7"""

    def check_cut(self, r, t):
        s = r.at(t)
        self.assertEqual((s["open"], s["problem"], s["visits"], s["waste"]), (0, 1, 3, 90))
        self.near(s["tare_g"], 4000)

    def test_with_cat_moving(self):
        r = Run(QUIET + "15 9460 60\n60 silent\n")
        self.check_cut(r, 47)
        self.assertEqual(len(r.records), 1)
        self.assertTrue(r.records[0]["silent"] and r.records[0]["box"]["low_end"])
        self.assertEqual(r.end["kg"], [5.4, 7.2])
        self.assertEqual(r.end["type"], "")

    def test_with_cat_still(self):
        self.check_cut(Run(QUIET + "15 9460 60\n10 9460 1\n300 silent\n"), 57)
        r = Run(QUIET + "15 9460 60\n10 9460 1\n300 silent\n")
        self.check_cut(r, 344)

    def test_stuck_value(self):
        self.check_cut(Run(QUIET + "15 9460 60\n60 stuck\n"), 47)

    def test_garbage_out_of_range(self):
        self.check_cut(Run(QUIET + "15 9460 60\n60 90000\n"), 47)

    def test_cat_leaves_unseen(self):
        r = Run(QUIET + "15 9460 60\n60 silent\n150 4035\n")
        self.assertEqual((r.end["open"], r.end["problem"], r.end["visits"], r.end["waste"]), (0, 0, 3, 90))
        self.near(r.end["tare_g"], 4035)

    def test_cat_still_there_after(self):
        r = Run(QUIET + "10 9460 60\n20 silent\n" + CAT_IN + "60 4030\n")
        self.assertEqual((r.end["open"], r.end["visits"], r.end["daily"]), (0, 4, [1, 0]))
        self.near(r.end["waste"], 120)

    def test_next_visit_is_normal(self):
        r = Run(QUIET + "15 9460 60\n60 silent\n150 4035\n" + CAT_IN + "60 4065\n")
        self.assertEqual((r.end["visits"], r.end["daily"], r.end["type"]), (4, [1, 0], "defecation"))
        self.near(r.end["waste"], 120)

    def test_idle_then_lower_is_not_a_scoop(self):
        r = Run(QUIET + "60 silent\n150 3880\n")
        self.assertEqual(r.at(35)["problem"], 1)
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 3, 90))
        self.near(r.end["tare_g"], 3880)

    def test_scoop_after_the_silence_counts(self):
        r = Run(QUIET + "60 silent\n20 4000\n2 5500 300\n20 3509\n30 3400 60\n20 3350\n2 6000 300\n150 3841\n")
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 0, 0))
        self.near(r.end["tare_g"], 3841)

    def test_lid_off_when_it_goes(self):
        r = Run(QUIET + "2 5500 300\n20 3509\n60 silent\n30 3509\n2 6000 300\n150 4000\n")
        self.assertEqual((r.at(60)["open"], r.at(60)["problem"]), (0, 1))
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 3, 90))
        self.near(r.end["tare_g"], 4000)

    def test_from_the_start(self):
        r = Run("90 silent\n150 4060\n", reset="power")
        self.assertEqual(r.at(20)["problem"], 1)
        self.assertEqual((r.end["open"], r.end["problem"]), (0, 0))
        self.near(r.end["tare_g"], 4060)
        self.totals_unknown(r.end)

    def test_flapping(self):
        r = Run(QUIET + "15 9460 60\n" + "15 silent\n2 9460 60\n" * 4 + "30 silent\n")
        self.assertEqual((r.end["open"], r.end["problem"], r.end["visits"], r.end["waste"]), (0, 1, 3, 90))

    def test_short_gap_is_no_problem(self):
        r = Run(QUIET + "15 9460 60\n7 silent\n" + CAT_IN + "60 4030\n")
        self.assertFalse(any(s["problem"] for s in r.states))
        self.assertEqual(r.end["visits"], 4)


    def test_scoop_with_the_lid_off_all_along(self):
        r = Run(QUIET + "2 5500 300\n20 3509\n15 silent\n5 3509\n30 3400 60\n20 3350\n2 6000 300\n150 3841\n")
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 0, 0))

    def test_back_lower_by_about_the_lid_is_not_a_scoop(self):
        for level in (3300, 3400, 3509):
            r = Run(QUIET + f"60 silent\n400 {level}\n")
            self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 3, 90))

    def test_cat_counted_by_the_timeout_is_not_counted_again(self):
        r = Run(QUIET + "15 9460 60\n135 9460 3\n15 silent\n10 9460 3\n20 9460 60\n60 4030\n")
        self.assertEqual((r.end["visits"], r.end["daily"]), (4, [1, 0]))
        self.near(r.end["waste"], 120)

    def test_deep_clean_around_a_silence(self):
        r = Run(QUIET + "3 2000 800\n20 0\n20 silent\n10 0\n3 1500 500\n20 1680\n10 4000 60\n60 5680\n")
        self.assertEqual((r.end["open"], r.end["visits"], r.end["waste"]), (0, 0, 0))
        self.near(r.end["litter"], 4.0, 0.05)


class FalseRefill(SimTest):
    """About 2 kg stood on the box for a minute and stayed in Litter Remaining"""

    ON = "2 5500 300\n60 5980\n"  # 1980 g, set down and left still
    OFF = "2 5000 300\n60 4000\n"

    def undone(self, r, tare=4000, visits=3, waste=90):
        self.assertEqual((r.end["open"], r.end["visits"], r.end["full"]), (0, visits, 2.5))
        self.near(r.end["waste"], waste)
        self.near(r.end["litter"], 2.0, 0.005)
        self.near(r.end["tare_g"], tare)

    def test_taken_off_quickly(self):
        r = Run(QUIET + self.ON + self.OFF)
        self.assertEqual(r.at(80)["full"], 2.5)  # never raised automatically
        self.near(r.at(80)["litter"], 4.3, 0.01)  # it did count as a refill first
        self.undone(r)
        self.assertEqual(r.records[-1]["box"]["kind"], "none")

    def test_auto_full_litter_raises_and_undoes(self):
        r = Run(QUIET + order("settings", id="0000000b", auto_full_litter=True) + "5 4000\n" + self.ON + self.OFF)
        last = Messages.of(r, "stats")[-1][1]
        self.assertEqual((last["auto_full_litter"], last["set_result"]), (True, "applied"))
        self.assertEqual(r.at(90)["full"], 4.4)
        self.undone(r)

    AUTO = QUIET + order("settings", id="0000000b", auto_full_litter=True) + "5 4000\n"
    CLEAN = "3 2000 800\n20 0\n5 1500 300\n20 1680\n"  # box away, back empty

    def test_raise_undone_when_put_down_with_a_deep_clean(self):
        for litter_g, full in ((2320, 2.5), (2700, 2.7)):
            level = 1680 + litter_g
            r = Run(self.AUTO + self.CLEAN + f"10 {level + 1980} 60\n60 {level + 1980}\n2 5000 300\n60 {level}\n")
            self.assertGreater(r.at(150)["full"], 4.2)
            self.near(r.end["full"], full, 0.11)
            self.near(r.end["litter"], litter_g / 1000, 0.01)

    def test_raises_undone_for_two_things(self):
        two = self.AUTO + self.ON + "2 6300 300\n60 6980\n"
        for first_off in (5980, 5000):
            r = Run(two + f"2 6300 300\n60 {first_off}\n" + self.OFF)
            self.assertEqual(r.end["full"], 2.5, first_off)
            self.near(r.end["litter"], 2.32, 0.33)

    def test_raise_undone_after_hours_but_not_days(self):
        for wait_s, full in ((10800, 2.5), (90000, 4.4)):
            r = Run(self.AUTO + self.ON + f"{wait_s} 5980\n" + self.OFF)
            self.assertEqual(r.end["full"], full, wait_s)

    def test_raise_stays_for_real_litter(self):
        for after in ("40 5700 80\n60 5830\n", "40 5300 80\n60 5600\n"):  # scooped out 150 g, 380 g
            r = Run(self.AUTO + self.ON + after)
            self.assertEqual((r.end["visits"], r.end["full"]), (0, 4.4))

    def test_full_set_by_hand_since_stays(self):
        by_hand = order("settings", id="0000000d", litter_full_kg=5.0) + "5 5980\n"
        r = Run(self.AUTO + self.ON + by_hand + "10800 5980\n" + self.OFF)
        self.assertEqual(r.end["full"], 5.0)

    def test_taken_off_slowly_is_not_a_scoop(self):
        self.undone(Run(QUIET + self.ON + "30 5000 300\n60 4000\n"))

    def test_put_on_twice(self):
        self.undone(Run(QUIET + (self.ON + self.OFF) * 2))

    def test_visit_in_between(self):
        r = Run(QUIET + self.ON + CAT_IN.replace("9460", "11440") + "60 6010\n2 5000 300\n60 4030\n")
        self.undone(r, tare=4030, visits=4, waste=120)

    def test_scooped_in_between(self):
        r = Run(QUIET + self.ON + "40 5700 80\n60 5830\n2 5000 300\n60 3850\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))
        self.near(r.end["litter"], 2.17, 0.01)

    def test_scooped_in_the_same_go(self):
        r = Run(QUIET + "30 3700 80\n5 3850\n2 5000 300\n60 5830\n2 5000 300\n60 3850\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))
        self.near(r.end["litter"], 2.17, 0.01)

    def test_real_refill_stays(self):
        r = Run(QUIET + self.ON + CAT_IN.replace("9460", "11440") + "60 6010\n")
        self.assertEqual((r.end["visits"], r.end["full"]), (4, 2.5))
        self.near(r.end["litter"], 4.3, 0.01)

    def test_scoop_after_a_refill_counts(self):
        r = Run(QUIET + self.ON + "40 5700 80\n60 5830\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))
        self.near(r.end["litter"], 4.15, 0.01)

    def test_big_scoop_after_a_small_refill_counts(self):
        r = Run(QUIET + "2 4900 300\n60 5000\n40 4300 80\n60 4600\n")
        self.assertEqual((r.at(80)["full"], r.end["visits"], r.end["waste"], r.end["full"]), (2.5, 0, 0, 2.5))
        self.near(r.end["litter"], 2.92, 0.01)

    def test_taken_off_and_scooped_in_one_go(self):
        r = Run(QUIET + self.ON + "2 5000 300\n40 3700 80\n60 3850\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))
        self.near(r.end["litter"], 2.17, 0.01)

    def test_taken_off_with_something_else_in_one_quick_go(self):
        r = Run(QUIET + self.ON + "2 5000 300\n60 3900\n")
        self.assertEqual((r.end["visits"], r.end["full"]), (3, 2.5))
        self.near(r.end["litter"], 2.22, 0.01)

    def test_much_later_is_not_undone(self):
        r = Run(QUIET + self.ON + "7300 5980\n30 5000 300\n60 4000\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))

    def test_reset_clean_forgets_it(self):
        r = Run(QUIET + self.ON + "press Reset Clean\n20 5980\n30 5000 300\n60 4000\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["full"]), (0, 0, 2.5))

    def test_lid_opened_to_take_it_out(self):
        r = Run(QUIET + self.ON + "2 7500 300\n10 5489\n3 4500 300\n10 3509\n2 6000 300\n60 4000\n")
        self.undone(r)


class Provenance(SimTest):
    """What a recording says of the scale and firmware it was made with."""

    def test_visit(self):
        r = Run(QUIET + CAT_IN + "60 4030\n", SIM_CALTARE="1000", SIM_CAL_AT="1790000000", SIM_DRIFT="-12.5")
        rec = r.records[-1]
        self.assertIsNotNone(rec["visit"])
        self.assertEqual(rec["calibration"], {"coefficient": 20000, "tare": 1000, "at": 1790000000, "zero_drift": -12.5})
        self.assertEqual(rec["fw"]["build"], "00000000")

    def test_scoop(self):
        r = Run(QUIET + "40 3900 100\n60 3900\n")
        self.assertEqual(r.records[-1]["box"]["kind"], "scoop")
        self.assertEqual(r.records[-1]["calibration"]["coefficient"], 20000)

    def test_unknown_is_null(self):
        """`nan` isn't JSON: the app would refuse the whole recording"""
        cal = Run(QUIET + CAT_IN + "60 4030\n").records[-1]["calibration"]
        self.assertEqual((cal["at"], cal["zero_drift"]), (None, None))

    def test_visit_that_corrects_the_zero(self):
        """The bare board reads 50 g: the tare is corrected after it, the recording keeps the one it was weighed with"""
        r = Run(QUIET + "3 2000 800\n40 50\n3 3000 800\n60 4050\n")
        self.near(r.end["caltare"], 1000, 60)
        self.assertEqual(r.records[0]["calibration"]["tare"], 0)

    def test_calibrating_forgets_the_old_drift(self):
        r = Run(Minor.CALIBRATE + CAT_IN + "60 4030\n", SIM_DRIFT="-12.5")
        self.assertIn("New coefficient", r.log)
        self.assertNotEqual(r.records[-1]["calibration"]["zero_drift"], -12.5)


class Calibration(SimTest):
    """Two presses of Calibrate Scale, or both numbers at once"""
    # The bare plate reads 1000 counts. Too little noise to matter, enough not to be a stuck scale.
    BUTTONS = "press Calibrate Scale\n3 50 0.05\n5 1050 0.05\npress Calibrate Scale\n3 1050 0.05\n"
    ORDER = "11 50 0.05\n" + order("calibration", zero=1000, per_kg=20000)
    BARE = "10 50 0.05\n"
    ROUTES = (BUTTONS, ORDER)

    def stored(self, s):
        self.near(s["coef"], 20000, 20)
        self.near(s["caltare"], 1000, 3)
        self.assertEqual(s["cals"], 1)

    def test_page_and_buttons_store_the_same(self):
        ends = [Run(self.BARE + how + "1 50 0.05\n", SIM_COEF="14000", SIM_CALTARE="500", SIM_TARE_G="5679",
                    SIM_DRIFT="-12.5") for how in self.ROUTES]
        for r in ends:
            self.stored(r.end)
            self.near(r.end["tare_g"], 3950, 6)  # 5.679 kg * 14000 + 500 = 80006 counts
            self.assertIn("New coefficient", r.log)
        self.near(ends[0].end["tare_g"], ends[1].end["tare_g"], 1)

    def test_first_calibration_leaves_no_tare(self):
        for how in self.ROUTES:
            r = Run(self.BARE + how + "1 50 0.05\n", SIM_COEF="1", SIM_TARE_G="12345000")
            self.assertEqual(r.at(self.seconds(self.BARE))["tare_g"], 12345000)
            self.stored(r.end)
            self.near(r.end["tare_g"], 0, 1)

    def test_second_keeps_the_level(self):
        """The box weighed 5714 g before, and 4000 g by the new calibration"""
        for how in self.ROUTES:
            r = Run("20 4050 0.05\n3 2000 800\n" + self.BARE + how + "2 50 0.05\n3 3000 800\n60 4050 0.05\n",
                    SIM_COEF="14000", SIM_CALTARE="1000", SIM_TARE_G="5714")
            saved = next(s for s in r.states if s["cals"])
            self.near(saved["tare_g"], 4000)
            self.stored(saved)
            self.near(r.end["tare_g"], 4000)
            self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (3, 90, 0))

    def test_no_weight_changes_nothing(self):
        for how, refusal in (("press Calibrate Scale\n5 50 0.05\npress Calibrate Scale\n5 50 0.05\n", "No weight seen"),
                             (order("calibration", zero=1000, per_kg=999), "Not a calibration")):
            r = Run(self.BARE + how + "2 50 0.05\n", SIM_CALTARE="500", SIM_TARE_G="4000")
            self.logged(r, refusal)
            self.assertEqual({(s["coef"], s["caltare"], s["cals"]) for s in r.states}, {(20000, 500, 0)})

    def test_saved_while_the_buttons_wait(self):
        """The second press waits for the weight to stand still, and its tare is gone by then"""
        r = Run(self.BARE + "press Calibrate Scale\n3 50 0.05\n1 1050 0.05\npress Calibrate Scale\n0.5 1050 0.05\n"
                + order("calibration", zero=1000, per_kg=20000) + "15 1050 0.05\n", SIM_COEF="14000")
        self.stored(r.end)
        self.logged(r, "Press dropped")

    def test_saved_while_the_buttons_wait_in_vain(self):
        """The weight never stands still: what was saved meanwhile is still what the text says"""
        r = Run(self.BARE + "press Calibrate Scale\n3 50 0.05\n1 1050 0.05\npress Calibrate Scale\n5 1050 80\n"
                + order("calibration", zero=1000, per_kg=20000) + "15 1050 80\n")
        self.logged(r, "Failed to capture weight value")
        self.assertEqual((r.end["cals"], r.end["step"]), (1, "Calibrated"))

    @staticmethod
    def seconds(steps):
        return sum(float(ln.split()[0]) for ln in steps.splitlines() if ln[0].isdigit())


class SetupHold(SimTest):
    """Visits are held while the setup page is in use"""
    ON, OFF, SURE, TOUCH = (f"order hold {what}\n" for what in ("on", "off", "sure", "touch"))
    OK, VISIT_OPEN, BOX_AWAY, LID_OFF, MOVING, CHANGED = range(6)  # box::HoldAnswer
    HELD = QUIET + ON + "1 4000\n"  # 21 s; started before anything moves
    CALIBRATED = order("calibration", zero=0, per_kg=20000)
    LIFTED = "5 1500 300\n20 0\n"

    @staticmethod
    def off_on(w, s, back=4000):
        """The box off, a known weight on, the box back"""
        return f"5 1500 300\n20 0\n{s} {w}\n20 0\n5 1500 300\n20 {back}\n"

    def kept(self, r, litter=2.0):
        e = r.end
        self.assertEqual((e["visits"], e["waste"], e["litter"], e["open"], e["held"]), (3, 90, litter, 0, 0))
        self.near(e["tare_g"], 4000)
        self.assertEqual(r.records, [])

    def ended(self, r, at, tare):
        """The hold is over and no event is open; the totals are the test's to check"""
        s = r.at(at)
        self.assertEqual((s["open"], s["held"]), (0, 0), s)
        self.near(s["tare_g"], tare)
        return s

    def all_unknown(self, s):
        self.totals_unknown(s)
        self.assertTrue(math.isnan(s["litter"]) and all(map(math.isnan, s["saved"])), s)

    def no_clean_made_up(self, r):
        self.assertLessEqual({x["box"]["kind"] for x in r.records}, {"none", "lifted"})
        self.assertEqual(r.end["full"], 2.5)

    def test_known_weight_is_not_a_clean(self):
        for w in (1000, 2000, 5400, 7200):
            for s in (15, 120):
                with self.subTest(w=w, s=s):
                    r = Run(self.HELD + self.off_on(w, s) + self.OFF + "60 4000\n")
                    self.assertEqual((r.at(25)["held"], r.at(25)["open"]), (1, 0))
                    self.kept(r)

    def test_started_with_the_box_already_off(self):
        rest = self.ON + "20 0\n30 2000\n10 0\n5 1500 300\n20 4000\n" + self.OFF + "60 4000\n"
        r = Run(QUIET + "5 1500 300\n3 0\n" + rest)
        self.assertEqual((r.at(27)["open"], r.at(29)["open"], r.at(29)["held"]), (1, 0, 1))
        self.near(r.at(29)["tare_g"], 4000)
        self.kept(r)
        # Off for so long that the event has ended by itself.
        r = Run(QUIET + self.LIFTED + rest)
        self.assertEqual([x["box"]["kind"] for x in r.records], ["none"])
        r.records.clear()
        self.kept(r)

    def test_calibrated_again_during_it(self):
        """The same box read 5714 g by the old calibration"""
        r = Run(self.HELD + self.LIFTED + "20 2000\n" + self.CALIBRATED + "20 0\n5 1500 300\n20 4000\n"
                + self.OFF + "60 4000\n", SIM_COEF="14000", SIM_TARE_G="5714")
        self.assertEqual(r.end["cals"], 1)
        self.kept(r)

    def test_scooped_during_it(self):
        r = Run(self.HELD + self.off_on(1000, 15, 3850) + self.OFF + "20 3850\n" + self.SURE + "60 3850\n")
        self.assertEqual((r.at(124)["held"], r.at(124)["answer"], r.at(124)["visits"]), (1, self.CHANGED, 3))
        s = self.ended(r, 200, 3850)
        self.assertEqual((s["visits"], s["waste"], s["litter"], r.records), (0, 0, 2.17, []))

    def test_litter_added(self):
        r = Run(self.HELD + self.off_on(1000, 15, 4900) + self.OFF + "20 4900\n" + self.SURE + "60 4900\n", end="restart")
        self.assertEqual((r.at(124)["held"], r.at(124)["answer"], r.at(124)["visits"]), (1, self.CHANGED, 3))
        self.all_unknown(self.ended(r, 200, 4900))
        self.assertEqual(r.records, [])
        self.all_unknown(Run("20 4900\n", prefs=r.dir).end)

    def test_a_lot_of_litter_added(self):
        """Heavy enough for a cat: the event after it finds out that it isn't one"""
        r = Run(self.HELD + self.off_on(1000, 15, 8000) + self.SURE + "90 8000\n")
        self.totals_unknown(self.ended(r, 9999, 8000))

    def confirmed(self, before, g, noise, **env):
        """Finish is refused, "that's the box" is not; 10 min later a cat"""
        still = f"{g} {noise}\n"
        r = Run(before + "5 1500 300\n30 " + still + self.OFF + "15 " + still + self.SURE + "600 " + still + self.visit(g), **env)
        t = self.seconds_of(r, "held", 0)
        waiting, done, later = r.at(t - 2), r.at(t + 5), r.at(t + 590)
        self.assertEqual((waiting["held"], waiting["answer"], done["answer"]), (1, self.CHANGED, self.OK))
        for s in (done, later):
            self.near(s["tare_g"], g, 10)
            self.all_unknown(s)
            self.assertEqual((s["daily"], s["kg"], s["open"]), ([0, 0], [5.4, 7.2], 0))
        self.assertEqual([x["visit"]["cat"] for x in r.records if x["visit"] and x["visit"]["cat"] >= 0], [0])
        self.one_visit(r, g + 30)

    def test_confirmed_with_litter_that_weighs_like_a_cat(self):
        """The noise of a real scale is enough to pass for a cat that sits there"""
        for more, noise in ((2800, 0.5), (2800, 2.5), (5000, 2.5), (5400, 2.5), (7200, 2.5)):
            with self.subTest(more=more, noise=noise):
                self.confirmed(self.HELD + self.LIFTED, 4000 + more, noise)

    def test_confirmed_after_the_zero_moved(self):
        """Rewired: the box read -1000 g, and the new calibration carries that over as its tare"""
        self.confirmed("20 -1000\n" + self.ON + "1 -1000\n25 0\n" + self.CALIBRATED + "5 0\n", 4000, 2.5, SIM_CALTARE="-100000")

    CONFIRMED_WITH_A_CAT_IN = HELD + "3 7000 500\n15 9400\n" + SURE

    def test_cat_leaves_right_after_it_was_taken_for_the_box(self):
        """Activity is still on from before, so its leaving doesn't start any"""
        for wait, dig in ((0.5, 0), (1, 0), (3, 0), (1, 15), (1, 90)):
            with self.subTest(wait=wait, dig=dig):
                digs = f"{dig} 9400 60\n" if dig else ""
                r = Run(self.CONFIRMED_WITH_A_CAT_IN + f"{wait} 9400\n" + digs + "60 4030\n" + self.visit(4030))
                self.one_visit(r, 4060)
                self.assertEqual([x["visit"]["cat"] for x in r.records if x["visit"] and x["visit"]["cat"] >= 0], [0])

    def test_weight_taken_off_right_after_it_was_confirmed(self):
        for off in (1000, 2000, 3000):
            for wait in (1, 3):
                with self.subTest(off=off, wait=wait):
                    left = 9000 - off
                    r = Run(self.HELD + self.LIFTED + "5 1500 300\n30 9000\n" + self.SURE + f"{wait} 9000\n60 {left}\n" + self.visit(left))
                    self.one_visit(r, left + 30)

    def test_started_again_right_after_it_was_confirmed(self):
        """What comes off then belongs to the new hold"""
        r = Run(self.CONFIRMED_WITH_A_CAT_IN + "3 9400\n" + self.ON + "2 9400\n40 4000\n" + self.SURE + "20 4000\n" + self.visit(4000))
        self.assertEqual({x["open"] for x in r.states if 45 < x["t"] < 100}, {0})
        self.one_visit(r, 4030)

    def test_restarted_right_after_it_was_confirmed(self):
        a = Run(self.CONFIRMED_WITH_A_CAT_IN + "3 9400\n", end="restart")
        r = Run("20 9400\n60 4030\n" + self.visit(4030), prefs=a.dir)
        self.one_visit(r, 4060)

    def test_soon_after_an_ordinary_finish(self):
        """The same records and totals as at any other time"""
        scoop, lid = "40 3700 80\n60 3850\n", "2 6000 300\n20 3509\n2 6000 300\n60 4000\n"
        for wait in (1, 3, 20, 50):
            for what, story, kinds, visits, tare in (
                    ("scoop", scoop, ["scoop"], 0, 3850), ("lid", lid, ["none", "none"], 3, 4000),
                    ("box", self.off_on(0, 20) + "60 4000\n", ["none", "lifted"], 3, 4000),
                    ("cat", CAT_IN + "60 4030\n", ["none"], 4, 4030)):
                with self.subTest(what=what, wait=wait):
                    seen, end = self.after_finish(wait, story)
                    self.assertEqual((seen, end["visits"], end["open"], end["full"]), (kinds, visits, 0, 2.5))
                    self.near(end["tare_g"], tare)

    def after_finish(self, wait, story):
        r = Run(self.HELD + self.off_on(2000, 15) + self.OFF + f"{wait} 4000\n" + story)
        return [x["box"]["kind"] for x in r.records], r.end

    def test_box_lifted_while_activity_is_still_on(self):
        """The tare didn't change, so nothing has to be caught: no extra record"""
        r = Run(self.HELD + "20 0\n5 1500 300\n1 4000\n" + self.OFF + "4.5 4000\n4 0\n5 1500 300\n60 4000\n")
        self.assertEqual((r.end["held"], r.end["visits"], r.records), (0, 3, []))
        self.near(r.end["tare_g"], 4000)

    WEIGHT_ON = HELD + LIFTED + "20 2000\n"  # 65 s

    def test_finish_with_the_weight_on(self):
        r = Run(self.WEIGHT_ON + self.OFF + "10 2000\n10 0\n5 1500 300\n20 4000\n" + self.OFF + "60 4000\n")
        self.assertEqual((r.at(70)["held"], r.at(70)["answer"]), (1, self.CHANGED))
        self.assertEqual(r.end["answer"], self.OK)
        self.kept(r)

    def test_finish_with_another_weight_on(self):
        """Lighter or heavier than the box: neither can be told from a scooped or refilled one"""
        for g in (3000, 3600, 5000, 7200):
            r = Run(self.HELD + self.LIFTED + f"20 {g}\n" + self.OFF + f"20 {g}\n10 0\n5 1500 300\n20 4000\n" + self.OFF + "60 4000\n")
            self.assertEqual((r.at(84)["held"], r.at(84)["answer"]), (1, self.CHANGED), g)
            self.kept(r)

    CAT_STAYS = HELD + "10 9460 60\n20 9460 3\n%s20 9460 3\n40 9460 60\n60 4030\n"

    def test_finish_with_a_cat_in(self):
        r = Run(self.CAT_STAYS % self.OFF + self.OFF + "20 4030\n" + self.SURE + "20 4030\n")
        for t in (69, 185):  # with the cat in, and heavier by what it left
            self.assertEqual((r.at(t)["held"], r.at(t)["answer"], r.at(t)["visits"]), (1, self.CHANGED, 3), t)
        self.all_unknown(self.ended(r, 9999, 4030))

    def test_finish_with_a_cat_in_after_all(self):
        """Taken for the box, so this visit isn't recognised. Its leaving is no clean, and the next visit is right"""
        r = Run(self.CAT_STAYS % self.SURE)
        self.near(r.at(69)["tare_g"], 9460, 10)
        self.all_unknown(self.ended(r, 9999, 4030))
        self.assertEqual([(x["box"]["kind"], x["visit"]) for x in r.records], [("none", None)])
        self.assertEqual((r.end["daily"], r.end["kg"]), ([0, 0], [5.4, 7.2]))
        self.nothing_counted(r)
        self.one_visit(Run(self.CAT_STAYS % self.SURE + self.visit(4030)), 4060)

    def test_finish_with_the_weight_on_after_all(self):
        s = self.ended(Run(self.WEIGHT_ON + self.SURE + "30 2000\n"), 95, 2000)
        self.assertEqual((s["visits"], s["waste"], s["litter"], s["answer"]), (0, 0, 0.32, self.OK))

    def test_finish_with_the_box_off(self):
        for how in (self.OFF, self.SURE):
            r = Run(self.HELD + self.LIFTED + how + "20 0\n5 1500 300\n20 4000\n" + self.OFF + "60 4000\n")
            self.assertEqual((r.at(60)["held"], r.at(60)["answer"]), (1, self.BOX_AWAY))
            self.kept(r)

    def test_finish_with_the_lid_off(self):
        r = Run(self.HELD + "2 6000 300\n20 3509\n" + self.OFF + "10 3509\n2 6000 300\n20 4000\n" + self.OFF + "60 4000\n")
        self.assertEqual((r.at(50)["held"], r.at(50)["answer"]), (1, self.LID_OFF))
        self.kept(r)

    def test_finish_while_it_moves(self):
        r = Run(self.HELD + "20 4000 80\n" + self.OFF + "20 4000 80\n20 4000\n" + self.OFF + "60 4000\n")
        self.assertEqual((r.at(48)["answer"], r.at(52)["held"], r.at(52)["answer"]), (self.OK, 1, self.MOVING))
        self.kept(r)

    def test_finish_with_a_silent_scale(self):
        """The last reading is still there, and says nothing"""
        r = Run(self.HELD + "30 silent\n" + self.OFF + "20 silent\n")
        self.assertEqual((r.end["held"], r.end["answer"], r.end["visits"]), (1, self.MOVING, 3))

    def test_timed_out_with_the_weight_on(self):
        r = Run(self.HELD + self.LIFTED + "900 2000\n10 0\n5 1500 300\n60 4000\n")
        self.assertEqual((r.at(858)["held"], r.at(862)["held"]), (1, 0))
        self.all_unknown(self.ended(r, 930, 2000))
        self.all_unknown(self.ended(r, 9999, 4000))
        self.no_clean_made_up(r)

    BACK = "10 0\n5 1500 300\n90 4000\n"
    LID_FIRST = "2 6000 300\n10 3509\n"  # the tracker doesn't see it go back on while the box is off

    def nothing_counted(self, r):
        self.assertTrue(all(x["visits"] != 0 and x["waste"] != 0 for x in r.states))
        self.assertTrue(all(math.isnan(x["litter"]) or x["litter"] == 2.0 for x in r.states))
        self.assertEqual({x["full"] for x in r.states}, {2.5})
        self.no_clean_made_up(r)

    def never_a_clean(self, story, before=""):
        """Nothing counted or changed from the time-out on; the box is back at 4000 g"""
        r = Run(self.HELD + before + self.LIFTED + story + self.BACK)
        self.all_unknown(self.ended(r, 9999999, 4000))
        self.assertEqual(r.end["daily"], [0, 0])
        self.nothing_counted(r)

    def test_timed_out_with_a_weight_heavier_than_the_box(self):
        """After 2 h a refill that comes off again is no longer undone. 9400 g: as much as a cat in it"""
        for g in (4500, 5000, 6000, 7200, 9400):
            for s in (900, 11000):
                with self.subTest(g=g, s=s):
                    self.never_a_clean(f"{s} {g}\n")

    def test_timed_out_with_a_lighter_weight_that_is_moved_later(self):
        for g in (3600, 3900):
            with self.subTest(g=g):
                self.never_a_clean(f"900 {g}\n25 {g} 80\n60 {g}\n")

    def test_timed_out_with_a_weight_like_the_empty_box(self):
        self.never_a_clean("900 1680\n")
        self.never_a_clean("900 1680\n25 1680 80\n60 1680\n")

    def test_timed_out_with_the_lid_taken_off_before_the_box(self):
        """The tracker then takes any weight for a box with its lid off"""
        for story in ("900 7200\n", "900 5000\n25 5000 80\n60 5000\n", "900 3000\n25 3000 80\n60 3000\n"):
            with self.subTest(story=story):
                self.never_a_clean(story, before=self.LID_FIRST)

    def test_timed_out_with_a_weight_like_the_empty_box_without_its_lid(self):
        self.never_a_clean("900 1300\n25 1300 80\n60 1300\n")

    def test_timed_out_with_a_weight_lifted_and_put_back(self):
        """Off the plate and back, which the box does too"""
        for g in (2000, 4500, 5000, 7200):
            for before in ("", self.LID_FIRST):
                with self.subTest(g=g, lid_first=bool(before)):
                    self.never_a_clean(f"900 {g}\n10 0\n60 {g}\n", before=before)

    def test_timed_out_with_a_weight_put_back_elsewhere_or_another_one(self):
        for g, then in ((2000, 2040), (4500, 4525), (5000, 5025), (5000, 5040), (7200, 7225), (2000, 7200), (5000, 7200)):
            with self.subTest(g=g, then=then):
                self.never_a_clean(f"900 {g}\n10 0\n60 {then}\n")

    def test_after_any_time_out(self):
        """Whatever is on: no clean made up, and the next visit is counted"""
        for g in (600, 1300, 2000, 3600, 4500, 7200):
            for before in ("", self.LID_FIRST):
                with self.subTest(weight=g, lid_first=bool(before)):
                    self.next_visit_counts(before + self.LIFTED + f"900 {g}\n" + self.BACK, 4000)
        for more in (-900, -400, -150, 50, 700, 1500):
            with self.subTest(litter=more):
                self.next_visit_counts(self.off_on(1000, 15, 4000 + more) + f"1000 {4000 + more}\n", 4000 + more)

    def next_visit_counts(self, story, box_g):
        self.one_visit(Run(self.HELD + story + self.visit(box_g)), box_g + 30)

    def one_visit(self, r, tare):
        self.all_unknown(self.ended(r, 9999, tare))
        self.assertEqual((r.end["daily"], r.records[-1]["visit"]["cat"]), ([1, 0], 0))
        self.near(r.records[-1]["visit"]["waste_weight"], 30)
        self.nothing_counted(r)

    @staticmethod
    def visit(box_g):
        return CAT_IN.replace("9460", str(box_g + 5460)) + f"60 {box_g + 30}\n"

    def test_timed_out_with_litter_added(self):
        self.visit_after_a_time_out(50, 300, 700, 1500)

    def test_timed_out_with_litter_taken_out(self):
        self.visit_after_a_time_out(-100, -150, -400, -700, -900)

    def visit_after_a_time_out(self, *changes):
        for more in changes:
            with self.subTest(more=more):
                g = 4000 + more
                r = Run(self.HELD + self.off_on(1000, 15, g) + f"1000 {g}\n" + self.visit(g))
                self.all_unknown(self.ended(r, 9999, g + 30))
                self.assertEqual((r.end["daily"], r.end["full"], r.records[-1]["visit"]["cat"]), ([1, 0], 2.5, 0))
                self.assertTrue(all(x["visits"] != 0 and x["waste"] != 0 for x in r.states))
                self.near(r.records[-1]["visit"]["waste_weight"], 30)

    def cleans_count(self, before, g):
        """The box stands at `g`: a scoop, a top-up and a deep clean are counted again"""
        r = Run(before + f"40 {g - 300} 80\n60 {g - 150}\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.records[-1]["box"]["kind"]), (0, 0, "scoop"))
        self.near(r.end["litter"], (g - 150 - 1680) / 1000, 0.011)
        r = Run(before + f"2 {g + 1600} 300\n60 {g + 1000}\n")
        self.assertIn("top_up", [x["box"]["kind"] for x in r.records])
        self.near(r.end["litter"], (g + 1000 - 1680) / 1000, 0.011)
        self.assertEqual(r.end["full"], 2.5)
        r = Run(before + self.LIFTED + "5 1500 300\n60 1680\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.records[-1]["box"]["kind"]), (0, 0, "deep_clean"))

    def test_doubt_ends_with_a_cat(self):
        self.cleans_count(self.HELD + self.off_on(1000, 15, 4900) + "1000 4900\n" + self.visit(4900), 4930)

    BOX_BACK = HELD + LIFTED + "900 2000\n" + BACK

    def test_doubt_stays_with_the_box_off_and_back(self):
        """A weight can come off and back too. The scoop is missed, and counts after the next cat"""
        scooped = self.BOX_BACK + "40 3700 80\n60 3850\n"
        r = Run(scooped)
        self.all_unknown(self.ended(r, 9999, 3850))
        self.nothing_counted(r)
        self.cleans_count(scooped + self.visit(3850), 3880)

    def test_doubt_stays_when_the_box_is_lifted_right_after_the_cat(self):
        """The tare is still the weight's, so the box coming back would be a refill"""
        r = Run(self.HELD + self.LIFTED + "900 2000\n10 0\n5 1500 300\n20 4000\n" + CAT_IN + "3 4030\n5 1500 300\n60 0\n5 1500 300\n90 4030\n")
        self.all_unknown(self.ended(r, 9999, 4030))
        self.nothing_counted(r)

    def test_doubt_stays_while_the_cat_still_sits_there(self):
        """The tare is held then, and may be the weight's: the cat leaving is no refill"""
        r = Run(self.HELD + self.LIFTED + "900 2000\n10 0\n5 1500 300\n5 4000\n15 9460 60\n150 9460 3\n10 9460 60\n90 4030\n")
        self.all_unknown(self.ended(r, 9999, 4030))
        self.nothing_counted(r)

    def test_doubt_ends_with_reset_clean(self):
        """The user says that the box is there, and clean"""
        pressed = self.BOX_BACK + "press Reset Clean\n30 4000\n"
        s = self.ended(Run(pressed), 9999, 4000)
        self.assertEqual((s["visits"], s["waste"], s["litter"]), (0, 0, 2.32))
        self.cleans_count(pressed, 4000)

    def test_doubt_stays_when_reset_clean_is_ignored(self):
        """Pressed while it moves, or during a new hold"""
        moving = "5 4000 80\npress Reset Clean\n30 4000 80\n60 4000\n"
        held = self.ON + "5 4000\npress Reset Clean\n900 4000\n"
        for ignored in (moving, held):
            with self.subTest(ignored=ignored):
                r = Run(self.BOX_BACK + ignored + "40 3700 80\n60 3850\n")
                self.logged(r, "Reset Clean ignored")
                self.all_unknown(self.ended(r, 9999, 3850))
                self.nothing_counted(r)

    def test_doubt_stays_after_the_lid_was_off(self):
        """The scoop after it is missed: the lid says nothing about what is on"""
        r = Run(self.HELD + self.off_on(1000, 15, 4900) + "1000 4900\n2 6900 300\n20 4409\n2 6900 300\n60 4900\n40 4600 80\n60 4750\n")
        self.all_unknown(self.ended(r, 9999, 4750))
        self.nothing_counted(r)

    def test_scooped_after_a_time_out_with_the_weight_on(self):
        """Missed: nobody knows that it was the box that got lighter"""
        r = Run(self.HELD + self.LIFTED + "11000 5000\n10 0\n5 1500 300\n90 3850\n")
        self.all_unknown(self.ended(r, 9999999, 3850))

    def test_new_hold_in_doubt(self):
        """The box as it was before everything looks scooped next to the weight"""
        done = (self.HELD + self.LIFTED + "900 5000\n" + self.ON + "5 5000\n10 0\n5 1500 300\n20 4000\n"
                + self.OFF + "20 4000\n" + self.SURE + "60 4000\n")
        r = Run(done)
        self.assertEqual((r.at(1003)["held"], r.at(1003)["answer"], r.end["answer"]), (1, self.CHANGED, self.OK))
        self.all_unknown(self.ended(r, 9999, 4000))
        self.assertTrue(all(x["visits"] != 0 for x in r.states))
        self.cleans_count(done, 4000)

    def finished_with_the_box_back(self, g):
        """Timed out with `g` on, then a new hold, finished with the box on again"""
        return (self.HELD + self.LIFTED + f"900 {g}\n" + self.ON + f"5 {g}\n10 0\n5 1500 300\n20 4000\n"
                + self.OFF + "20 4000\n" + self.SURE)

    def test_new_hold_in_doubt_with_the_box_much_heavier_than_the_weight(self):
        """Heavier by what a cat weighs, and a cat that gets in right after it"""
        for g in (1000, 1200):
            with self.subTest(g=g):
                r = Run(self.finished_with_the_box_back(g) + "10 4000\n" + self.visit(4000))
                self.assertEqual((r.at(1003)["held"], r.at(1003)["answer"], r.end["answer"]), (1, self.CHANGED, self.OK))
                self.one_visit(r, 4030)

    def test_new_hold_in_doubt_with_the_box_a_lid_lighter_than_the_weight(self):
        for wait in (10, 60):
            with self.subTest(wait=wait):
                r = Run(self.finished_with_the_box_back(4500) + f"{wait} 4000\n" + self.visit(4000))
                self.assertEqual((r.at(1003)["held"], r.at(1003)["answer"], r.end["answer"]), (1, self.CHANGED, self.OK))
                self.near(r.at(1010)["tare_g"], 4000)
                self.one_visit(r, 4030)

    def test_new_hold_in_doubt_finished_with_a_cat_in(self):
        """What it took for the box was a cat as well: its leaving is no clean"""
        r = Run(self.HELD + self.off_on(1000, 15, 4900) + "1000 4900\n" + self.ON + "5 4900\n10 10360 60\n20 10360 3\n"
                + self.SURE + "20 10360 3\n40 10360 60\n90 4930\n")
        self.all_unknown(self.ended(r, 9999, 4930))
        self.nothing_counted(r)

    def test_new_hold_in_doubt_with_the_weight_still_on(self):
        """Nothing changed since Start, and still it may not be the box"""
        for back in (self.BACK, self.BACK + self.SURE + "60 4000\n"):
            r = Run(self.HELD + self.LIFTED + "900 5000\n" + self.ON + "5 5000\n" + self.OFF + "20 5000\n" + back)
            self.assertEqual((r.at(985)["held"], r.at(985)["answer"]), (1, self.CHANGED))
            self.nothing_counted(r)
        self.all_unknown(self.ended(r, 9999, 4000))

    def test_new_hold_in_doubt_times_out_too(self):
        r = Run(self.HELD + self.LIFTED + "900 5000\n" + self.ON + "900 5000\n10 0\n5 1500 300\n90 4000\n")
        self.assertEqual((r.at(970)["held"], r.at(1850)["held"]), (1, 0))
        self.all_unknown(self.ended(r, 9999, 4000))
        self.no_clean_made_up(r)

    def test_timed_out_just_after_the_weight_was_moved(self):
        """Activity is still on when the scale comes to rest"""
        r = Run(self.HELD + self.LIFTED + "805 2000\n15 2000 80\n40 2000\n10 0\n5 1500 300\n60 4000\n")
        self.all_unknown(self.ended(r, 895, 2000))
        self.ended(r, 9999, 4000)
        self.no_clean_made_up(r)

    def test_timed_out_with_the_box_as_it_was(self):
        self.kept(Run(self.HELD + "960 4000\n"))

    def test_timed_out_with_the_box_away(self):
        r = Run(self.HELD + self.LIFTED + "900 0\n5 1500 300\n60 3850\n")
        self.all_unknown(self.ended(r, 930, 4000))
        s = self.ended(r, 9999, 3850)
        self.assertEqual((s["visits"], s["waste"]), (0, 0))  # judged against the old tare: scooped

    def test_timed_out_with_the_lid_off(self):
        r = Run(self.HELD + "2 6000 300\n940 3509\n2 6000 300\n60 4000\n")
        self.all_unknown(self.ended(r, 950, 3509))
        self.all_unknown(self.ended(r, 9999, 4000))
        self.no_clean_made_up(r)

    def test_timed_out_with_a_weight_like_the_box_without_its_lid(self):
        r = Run(self.HELD + self.LIFTED + "900 3509\n5 0\n3 3000 800\n60 4000\n")
        self.all_unknown(self.ended(r, 940, 3509))
        self.all_unknown(self.ended(r, 9999, 4000))
        self.no_clean_made_up(r)

    def test_timed_out_with_a_cat_in(self):
        r = Run(self.HELD + "830 4000\n30 9460 60\n20 9460 3\n10 9460 60\n60 4030\n")
        self.totals_unknown(r.end)
        self.assertEqual((r.end["held"], r.end["open"], r.end["daily"], len(r.records)), (0, 0, [1, 0], 1))
        self.assertEqual(r.records[0]["visit"]["cat"], 0)
        self.near(r.end["tare_g"], 4030)

    def test_touch_keeps_it_going(self):
        r = Run(self.HELD + ("600 4000\n" + self.TOUCH) * 2 + "960 4000\n")
        self.assertEqual(r.at(1520)["held"], 1)
        self.kept(r)

    def test_back_while_it_times_out(self):
        """Nothing stood still at the 14 minutes, so the end was waiting"""
        story = self.HELD + "830 4000\n40 4000 80\n%s15 4000 80\n60 4000\n"
        self.assertEqual(Run(story % "").end["held"], 0)
        r = Run(story % self.TOUCH + self.OFF + "60 4000\n")
        self.assertEqual(r.at(960)["held"], 1)
        self.kept(r)
        r = Run(story % self.OFF + self.OFF + "60 4000\n")
        self.assertEqual((r.at(960)["held"], r.at(960)["answer"]), (1, self.MOVING))
        self.kept(r)

    NEW = HELD + LIFTED + "20 2000\n" + CALIBRATED + "20 0\n5 1500 300\n"

    def test_new_box(self):
        r = Run(self.NEW + "20 4000\n" + self.OFF + "200 4000\n", SIM_COEF="1")
        s = self.ended(r, 9999, 4000)
        self.assertEqual((s["visits"], s["waste"], s["litter"], s["answer"]), (0, 0, 2.32, self.OK))
        self.assertEqual(r.records, [])

    def test_new_box_just_plugged_in(self):
        """The totals still wait for a reading, which can't come before the calibration"""
        r = Run("5 4000\n" + self.ON + "1 4000\n" + self.LIFTED + "20 2000\n" + self.CALIBRATED + "20 0\n5 1500 300\n20 4000\n"
                + self.OFF + "200 4000\n", SIM_COEF="1", reset="power")
        self.assertEqual((r.at(6)["held"], r.at(6)["answer"]), (1, self.OK))
        # Nothing comes back or is forgotten once there are readings, or after the minute it would have waited.
        for t in (75, 90):
            self.assertEqual((r.at(t)["held"], r.at(t)["saved"]), (1, [3, 90, 2.0]), t)
            self.totals_unknown(r.at(t))
        s = self.ended(r, 9999, 4000)
        self.assertEqual((s["visits"], s["waste"], s["litter"], s["answer"]), (0, 0, 2.32, self.OK))
        self.assertEqual((s["saved"], r.records), ([0, 0, 2.32], []))
        self.assertNotIn("[totals", r.log)

    def test_new_box_with_an_event_open(self):
        """Counts near 0 pass for kilograms before the calibration, and their noise for a visit"""
        r = Run("20 0 0.3\n" + self.ON + "20 0 0.3\n", SIM_COEF="1")
        self.assertEqual((r.at(19.9)["open"], r.end["open"], r.end["held"], r.end["answer"]), (1, 0, 1, self.OK))
        self.assertEqual(r.records, [])

    def test_new_box_left_to_time_out(self):
        """Nothing else would ever end the activity: the box stands far above the tare"""
        for g in (2400, 4000):  # less than half a cat, and more
            r = Run(self.NEW + f"1200 {g}\n" + CAT_IN.replace("9460", str(g + 5400)) + f"60 {g + 30}\n", SIM_COEF="1")
            self.near(r.at(1250)["tare_g"], g)
            self.assertEqual((r.at(1250)["open"], r.end["daily"]), (0, [1, 0]), g)

    def test_new_box_without_a_hold(self):
        """Calibrated by the buttons, then the box with its litter put on"""
        r = Run("20 4000\n" + self.LIFTED + "20 2000\n" + self.CALIBRATED + "20 0\n5 1500 300\n200 4000\n", SIM_COEF="1")
        self.assertEqual(r.end["cals"], 1)
        self.ended(r, 9999, 4000)

    def test_not_during_a_visit(self):
        story = QUIET + "15 9460 60\n%s20 9460 3\n10 9460 60\n60 4030\n"
        r, plain = Run(story % self.ON), Run(story % "")
        self.assertEqual((r.at(40)["held"], r.at(40)["answer"], r.at(40)["open"]), (0, self.VISIT_OPEN, 1))
        self.assertEqual((len(r.records), len(plain.records)), (1, 1))
        mine, same = r.records[0], plain.records[0]
        # Not `samples` or the time: the simulated clock can differ by one reading.
        self.assertEqual([mine["box"]["kind"], mine["config"], mine["continued"]], [same["box"]["kind"], same["config"], same["continued"]])
        for k in ("cat", "type", "weight_method"):
            self.assertEqual(mine["visit"][k], same["visit"][k])
        for k in ("cat_weight", "cat_weight_avg", "waste_weight"):
            self.near(mine["visit"][k], same["visit"][k], 1)
        self.near(mine["duration"], same["duration"], 1)
        self.assertEqual((r.end["visits"], r.end["daily"]), (4, [1, 0]))

    def test_not_with_a_cat_in_a_box_just_put_back(self):
        """It digs before the box has stood still, so the tracker doesn't know it is back"""
        r = Run(QUIET + "6 0\n4 9460 200\n" + self.ON + "10 9460 200\n20 9460 3\n10 9460 60\n60 4030\n")
        self.assertEqual((r.at(32)["held"], r.at(32)["answer"], r.at(32)["open"]), (0, self.VISIT_OPEN, 1))

    def test_not_while_the_totals_are_coming_back(self):
        r = Run("3 4000 80\n" + self.ON + "30 4000\n", reset="power")
        self.assertEqual((r.end["held"], r.end["answer"], r.end["visits"]), (0, self.VISIT_OPEN, 3))

    def test_visit_after_it(self):
        r = Run(self.HELD + self.off_on(1000, 15) + self.OFF + "30 4000\n" + CAT_IN + "60 4030\n")
        self.assertEqual((r.end["visits"], r.end["daily"], len(r.records)), (4, [1, 0], 1))
        self.near(r.end["waste"], 120)

    def test_cat_gets_in_right_after_it(self):
        """Activity is still on from the box being put back, so it doesn't start then"""
        r = Run(self.HELD + "20 0\n5 1500 300\n1 4000\n" + self.OFF + "6 4000\n" + CAT_IN + "60 4030\n")
        self.assertEqual((r.end["visits"], r.end["daily"], r.end["held"]), (4, [1, 0], 0))
        self.near(r.end["waste"], 120)

    def test_lid_back_on_while_the_box_was_off(self):
        """The tracker saw the lid come off, but not go back on"""
        lid_off_and_on = "2 6000 300\n40 3509\n2 6000 300\n60 4000\n"
        r = Run(self.HELD + "2 6000 300\n10 3509\n" + self.off_on(2000, 15) + self.OFF + "30 4000\n" + lid_off_and_on)
        done = self.seconds_of(r, "held", 0)
        live = {m["litter_kg"] is not None for t, m in Messages.of(r, "live") if done + 5 < t < done + 28}
        self.assertEqual(live, {True})
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["held"], r.end["open"]), (3, 90, 0, 0))
        self.near(r.end["tare_g"], 4000)

    def test_lid_off_all_along(self):
        """Off at Start and still off: the tracker keeps knowing it"""
        r = Run(QUIET + "2 6000 300\n300 3509\n" + self.ON + "20 3509\n" + self.OFF + "20 3509\n2 6000 300\n60 4000\n")
        self.assertEqual((r.at(341)["held"], r.at(355)["held"], r.end["visits"], r.end["waste"], r.end["full"]), (1, 0, 3, 90, 2.5))
        self.near(r.end["tare_g"], 4000)

    @staticmethod
    def seconds_of(r, key, value):
        """When it last changed to this value"""
        return next(b["t"] for a, b in reversed(list(zip(r.states, r.states[1:]))) if a[key] != b[key] == value)

    def test_not_when_the_cat_has_just_left(self):
        """The box lifted a few seconds later: the event still has the visit in it"""
        r = Run(QUIET + CAT_IN + "3 4030\n5 1500 300\n2 0\n" + self.ON + "60 0\n")
        self.assertEqual((r.at(76)["held"], r.at(76)["answer"], r.at(76)["open"]), (0, self.VISIT_OPEN, 1))
        self.assertEqual([x["visit"]["cat"] for x in r.records if x["visit"]], [0])

    def test_what_a_scoop_ends(self):
        """A refill that may be taken back, and a scale that may still read low"""
        r = Run(QUIET + FalseRefill.ON + self.ON + "1 5980\n20 5830\n" + self.SURE + "20 5830\n30 3850 80\n60 3850\n")
        self.assertEqual((r.end["visits"], r.end["full"], r.end["open"]), (0, 2.5, 0))
        self.near(r.end["litter"], 2.17, 0.01)
        r = Run(QUIET + CAT_IN + "200 3000\n" + self.ON + "1 3000\n20 2850\n" + self.SURE + "30 2850\n")
        self.assertEqual((r.end["visits"], r.end["held"]), (0, 0))
        self.assertIsNotNone(Messages.of(r, "live")[-1][1]["litter_kg"])

    def test_restart_during_it(self):
        r = Run(self.WEIGHT_ON, end="restart")
        self.assertEqual(r.end["held"], 1)
        self.kept(Run(QUIET, prefs=r.dir))

    def test_started_twice(self):
        """A second phone, or the page loaded again: the hold goes on, and so does what it knows"""
        r = Run(self.NEW + "20 4000\n" + self.ON + "5 4000\n" + self.OFF + "60 4000\n", SIM_COEF="1")
        self.assertEqual((r.end["held"], r.end["visits"], r.end["litter"]), (0, 0, 2.32))

    def test_finish_when_it_is_over(self):
        r = Run(QUIET + self.OFF + QUIET)
        self.assertEqual(r.end["answer"], self.OK)
        self.kept(r)

    def test_what_waits_and_what_is_ignored(self):
        asked = order("settings", id="0000000a", cat1_kg=5.2) + Orders.SCOOP
        r = Run(self.HELD + "press Set Full Litter Weight\n5 4000\npress Reset Clean\n" + asked + "30 4000\n"
                + self.OFF + "30 4000\n")
        held = r.at(54)
        self.assertEqual((held["held"], held["visits"], held["full"]), (1, 3, 2.5))
        self.logged(r, "Full Litter Weight not set")
        self.logged(r, "Reset Clean ignored")
        stats = Messages.of(r, "stats")
        self.assertTrue(all(m["set_id"] is None and m["clean_id"] is None for t, m in stats if t < 55), stats)
        self.assertEqual((stats[-1][1]["set_result"], stats[-1][1]["clean_result"], r.end["visits"]), ("applied", "applied", 0))
        live = Messages.of(r, "live")
        self.assertEqual({m["litter_kg"] for t, m in live if 21 < t < 54}, {None})
        self.assertIsNotNone(live[-1][1]["litter_kg"])


class Weights(SimTest):
    """One way to set the cat and box weights"""
    DURING = "15 9460 60\n%s20 9460 3\n10 9460 60\n90 4030\n"

    def kg_while_open(self, r):
        return {s["kg"][0] for s in r.states if s["open"]}

    def test_cat_weight_at_once(self):
        r = Run(QUIET + order("cat", slot=0, kg=5.9) + order("cat", slot=1, kg=0) + "5 4000\n")
        self.assertEqual(r.end["kg"], [5.9, 0])

    def test_cat_weight_waits_for_the_visit_and_wins(self):
        """The visit stores 5.46 kg when it ends; the newest value given meanwhile stays"""
        asked = order("cat", slot=0, kg=6.2) + order("cat", slot=0, kg=5.9) + order("cat", slot=1, kg=0)
        r = Run(QUIET + self.DURING % asked)
        self.assertEqual(self.kg_while_open(r), {5.4})
        self.assertEqual((r.end["kg"], r.end["daily"], r.end["visits"]), ([5.9, 0], [1, 0], 4))

    def test_cat_weight_waits_through_the_timeout(self):
        """The cat sits still: the first event times out, the second is it leaving"""
        r = Run(QUIET + "15 9460 60\n" + order("cat", slot=0, kg=5.9) + "150 9460 3\n10 9460 60\n90 4030\n")
        self.assertEqual(len(r.records), 2)
        self.assertNotIn(5.9, self.kg_while_open(r))
        self.assertEqual(r.end["kg"][0], 5.9)

    def test_cat_weight_given_in_a_visit_that_is_dropped(self):
        r = Run(QUIET + "10 4060\n" + order("cat", slot=0, kg=5.9) + "press Reset Clean\n20 4060\n")
        self.assertEqual((r.end["open"], r.end["kg"][0]), (0, 5.9))

    def test_cat_slot_outside_the_five(self):
        r = Run(QUIET + order("cat", slot=5, kg=5.9) + order("cat", slot=-1, kg=5.9) + "5 4000\n")
        self.assertEqual(r.end["kg"], [5.4, 7.2])

    def test_empty_box_typed(self):
        r = Run(QUIET + order("box", g=1700) + "30 4000\n")
        self.assertEqual((r.end["litter"], r.end["visits"], r.end["waste"]), (1.98, 3, 90))
        self.near(r.end["tare_g"], 4000)
        self.assertEqual(Messages.of(r, "stats")[-1][1]["box_g"], 1700)

    MEASURE = SetupHold.HELD + SetupHold.LIFTED + "5 1500 300\n20 1700\n" + order("box", g=1700, measured=True) + "1 1700\n"

    def test_empty_box_measured(self):
        r = Run(self.MEASURE + "3 3000 300\n20 4200\n" + SetupHold.OFF + "30 4200\n")
        s = r.at(Calibration.seconds(self.MEASURE))
        self.assertEqual((s["held"], s["litter"], s["visits"], s["waste"], s["full"]), (1, 0, 0, 0, 2.5))
        self.near(s["tare_g"], 1700)
        self.assertEqual((r.end["held"], r.end["visits"], r.end["waste"], r.end["litter"]), (0, 0, 0, 2.5))
        self.near(r.end["tare_g"], 4200)
        self.assertEqual(Messages.of(r, "stats")[-1][1]["box_g"], 1700)
        self.assertEqual(r.records, [])

    def test_empty_box_measured_needs_the_hold(self):
        r = Run(QUIET + order("box", g=1700, measured=True) + "30 4000\n")
        self.logged(r, "Empty Box Weight not set")
        self.assertEqual((r.end["litter"], r.end["visits"], r.end["waste"]), (2.0, 3, 90))
        self.near(r.end["tare_g"], 4000)
        self.assertEqual(Messages.of(r, "stats")[-1][1]["box_g"], 1680)

    def test_empty_box_outside_the_limits(self):
        r = Run(QUIET + order("box", g=5400) + order("box", g=2) + "30 4000\n")
        self.logged(r, "Empty Box Weight not set")
        self.assertEqual((r.end["litter"], Messages.of(r, "stats")[-1][1]["box_g"]), (2.0, 1680))


class SetupPage(SimTest):
    """The setup_page `facts` lambda, and what setup_logic.h answers to it"""
    # 4500 g stored, and the real box weighs 1690 g: under half, which the tracker calls "away".
    WRONG = QUIET + order("box", g=4500) + SetupHold.ON + "1 4000\n" + SetupHold.LIFTED + "20 1690\n"
    MEASURED = order("page_box", g="1690", measured="1")

    def test_a_wrong_box_weight_doesnt_block_the_right_one(self):
        r = Run(self.WRONG + self.MEASURED + "3 1690\n5 3000 300\n20 4200\n" + SetupHold.OFF + "30 4200\n")
        self.logged(r, "PAGEBOX 200")
        self.assertEqual((r.end["held"], r.end["answer"], r.end["visits"], r.end["waste"]), (0, SetupHold.OK, 0, 0))
        self.near(r.end["tare_g"], 4200)
        self.assertEqual(Messages.of(r, "stats")[-1][1]["box_g"], 1690)

    def test_an_empty_plate_is_no_box(self):
        r = Run(QUIET + SetupHold.ON + "1 4000\n" + SetupHold.LIFTED + order("page_box", g="500", measured="1") + "5 0\n")
        self.logged(r, "PAGEBOX 409")

    def test_a_moving_scale_is_no_box(self):
        r = Run(QUIET + SetupHold.ON + "1 4000\n" + SetupHold.LIFTED + "20 1690 15\n"
                + order("page_box", g="1690", measured="1") + "5 1690 15\n")
        self.logged(r, "PAGEBOX 409")

    def test_the_known_weight_is_no_box(self):
        r = Run(QUIET + SetupHold.ON + "1 4000\n" + SetupHold.LIFTED + "20 2000\n"
                + order("page_box", g="1690", measured="1") + "5 2000\n")
        self.logged(r, "PAGEBOX 409")

    def test_a_hold_timing_out_is_not_a_finish(self):
        """Never still, so the timed-out end waits its 60 s with the hold on"""
        r = Run(SetupHold.HELD + "930 4000 80\n")
        self.assertEqual((r.at(890)["held"], r.at(890)["finishing"]), (1, 0))
        self.assertEqual(r.end["held"], 0)

    def test_a_finish_that_was_asked_for_is_one(self):
        r = Run(SetupHold.HELD + "1 4000 80\n" + SetupHold.OFF + "30 4000 80\n")
        self.assertIn(1, {s["finishing"] for s in r.states})
        self.assertEqual(r.end["finishing"], 0)


class Minor(SimTest):
    # Quick enough that one event spans it: box off, tare, 1 kg on, weigh, box back.
    CALIBRATE = (QUIET + "3 2000 800\n5 0\npress Calibrate Scale\n2 0\n5 1000\npress Calibrate Scale\n2 1000\n"
                 "3 3000 800\n60 4000\n")

    def test_calibration_is_not_shifted_by_the_old_zero(self):
        """control5: the bare board read 50 g off before calibrating"""
        r = Run(self.CALIBRATE, SIM_CALTARE="1000", SIM_TARE_G="3950")
        self.assertIn("New coefficient", r.log)
        self.near(r.end["caltare"], 0, 60)
        self.near(r.end["coef"], 20000, 60)

    def test_calibration_converts_the_tare(self):
        """control11: it read 5714 g for 4000 g before; the box itself never changed"""
        r = Run(self.CALIBRATE, SIM_COEF="14000", SIM_TARE_G="5714")
        self.assertIn("New coefficient", r.log)
        self.assertEqual((r.end["visits"], r.end["waste"]), (3, 90))
        self.near(r.end["tare_g"], 4000, 15)

    def test_reset_clean_waits_for_a_steady_reading(self):
        """yaml22 control3"""
        r = Run(QUIET + "15 9460 60\npress Reset Clean\n20 9460 60\n60 4030\n")
        self.near(r.at(50)["tare_g"], 4000)
        self.near(r.end["tare_g"], 4030)
        self.assertEqual((r.end["visits"], r.end["daily"]), (4, [1, 0]))

    def test_reset_clean(self):
        r = Run(QUIET + "10 4060\npress Reset Clean\n20 4060\n")
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (0, 0, 0))
        self.near(r.end["tare_g"], 4060)

    def test_visit_survives_a_power_cut(self):
        """yaml7: the plug pulled 15 s after the cat left"""
        r = Run(QUIET + CAT_IN + "15 4030\n")
        self.assertEqual(r.end["visits"], 4)
        r = Run("20 4030\n", reset="power", prefs=r.dir)
        self.assertEqual((r.end["visits"], r.end["daily"]), (4, [1, 0]))


class PowerUp(SimTest):
    """yaml16 control2, control12, control8"""

    def test_unchanged(self):
        r = Run("30 4008\n", reset="power")
        self.assertEqual((r.end["visits"], r.end["waste"]), (3, 90))

    def test_scooped(self):
        r = Run("30 3850\n", reset="power")
        self.assertEqual((r.end["visits"], r.end["waste"]), (0, 0))
        self.near(r.end["tare_g"], 3850)

    def test_heavier_stays_unknown_after_restart(self):
        r = Run("90 4060\n", reset="power", end="restart")
        self.totals_unknown(r.end)
        self.totals_unknown(Run("20 4060\n", prefs=r.dir).end)

    def test_heavier_moves_the_tare(self):
        r = Run("30 4060\n" + CAT_IN + "60 4090\n", reset="power")
        self.near(r.at(25)["tare_g"], 4060)
        self.near(r.records[-1]["visit"]["waste_weight"], 30)

    def test_unsteady_stays_unknown_after_restart(self):
        r = Run("100 4100 80\n60 4060\n", reset="power", end="restart")
        self.totals_unknown(Run("20 4060\n", prefs=r.dir).end)

    def test_cat_in_the_box(self):
        r = Run("20 9460 2\n25 9460 60\n60 4030\n", reset="power")
        self.near(r.at(19)["tare_g"], 4000)
        self.near(r.end["tare_g"], 4030)

    def cat_seen(self, scenario, reset, tare):
        r = Run(scenario, reset=reset)
        self.assertEqual((r.records[-1]["visit"]["cat"], r.end["daily"], r.end["open"]), (0, [1, 0], 0))
        self.assertNotEqual(r.end["type"], "no_elimination")
        self.near(r.end["tare_g"], tare)

    def test_cat_gets_in_right_after(self):
        self.cat_seen("4 4000\n70 9460 60\n60 4030\n", "power", 4030)

    def test_restless_cat_in_the_box(self):
        self.cat_seen("3 9460 2\n25 9460 60\n60 4030\n", "power", 4030)

    def test_crash_during_a_visit(self):
        self.cat_seen("25 9460 60\n60 4030\n", "software", 4030)

    def test_long_dig_then_next_visit(self):
        r = Run("75 9460 60\n60 4060\n" + CAT_IN + "60 4090\n", reset="power")
        self.near(r.records[-1]["visit"]["waste_weight"], 30)

    def test_silent_first_then_lighter_is_unknown(self):
        self.totals_unknown(Run("30 silent\n150 3850\n", reset="power").end)

    def test_box_off_is_not_a_scoop(self):
        r = Run("30 0\n", reset="power")
        self.totals_unknown(r.end)
        self.near(r.end["tare_g"], 4000)

    def test_box_off_then_back_scooped(self):
        r = Run("30 0\n3 3000 800\n60 3800\n", reset="power")
        self.assertEqual((r.end["visits"], r.end["waste"]), (0, 0))
        self.near(r.end["tare_g"], 3800)

    def test_box_back_just_after_the_verdict(self):
        r = Run("7 0\n3 3000 800\n60 3800\n", reset="power")
        self.near(r.end["tare_g"], 3800)

    def test_lid_off_is_not_a_scoop(self):
        r = Run("30 3509\n2 6000 300\n60 4000\n", reset="power")
        self.totals_unknown(r.at(25))
        self.near(r.end["tare_g"], 4000)

    def test_unknown_totals_come_back_with_a_scoop(self):
        r = Run("30 4060\n40 3700 80\n60 3850\n", reset="power")
        self.assertEqual((r.end["visits"], r.end["waste"]), (0, 0))


def build():
    make_sim.make(OUT)
    log = subprocess.run(["esphome", "compile", "sim.yaml"], cwd=OUT, capture_output=True, text=True)
    if log.returncode:
        sys.exit(log.stdout[-4000:] + log.stderr[-2000:])


if __name__ == "__main__":
    if "--no-build" in sys.argv:
        sys.argv.remove("--no-build")
    else:
        build()
    names = sys.argv[1:]  # e.g. Silent or PowerUp.test_scooped; none = all
    load = unittest.defaultTestLoader
    suite = load.loadTestsFromNames(names, sys.modules["__main__"]) if names else load.loadTestsFromModule(sys.modules["__main__"])
    tests = [t for group in suite for t in (group if isinstance(group, unittest.TestSuite) else [group])]

    def one(test):
        result = unittest.TestResult()
        test.run(result)
        return test, result.failures + result.errors

    bad = 0
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for test, problems in pool.map(one, tests):
            bad += bool(problems)
            print("FAIL" if problems else "ok  ", test.id().split(".", 1)[1],
                  *(p[1].strip().splitlines()[-1] for p in problems))
    print(f"{len(tests) - bad}/{len(tests)} passed")
    sys.exit(bool(bad))
