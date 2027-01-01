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
        self.states, self.records = [], []
        for ln in p.stdout.splitlines():
            if ln.startswith("SIM "):
                self.states.append(json.loads(ln[4:].replace(":nan", ":NaN").replace("[nan", "[NaN").replace(",nan", ",NaN")))
            elif ln.startswith("REC "):
                self.records.append(json.loads(ln[4:]))

    def at(self, t):
        return [s for s in self.states if s["t"] <= t][-1]

    @property
    def end(self):
        return self.states[-1]


class SimTest(unittest.TestCase):
    def near(self, a, b, tol=6):
        self.assertAlmostEqual(a, b, delta=tol)

    def totals_unknown(self, s):
        self.assertTrue(math.isnan(s["visits"]) and math.isnan(s["waste"]), s)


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


class DeepClean(SimTest):
    """The box comes back 60 g heavier: wet, or with litter stuck to it"""

    CLEAN = QUIET + "3 2000 800\n20 0\n5 1500 300\n20 1740\n10 4000 60\n60 4060\n"

    def test_keeps_empty_box_weight(self):
        r = Run(self.CLEAN)
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"], r.end["box"]), (0, 0, 0, 1680))
        self.near(r.end["box_seen"], 1740)
        self.near(r.end["litter"], 2.38, 0.01)
        self.assertIn("deep_clean", [x["box"]["kind"] for x in r.records])

    def test_updates_it_with_the_switch_on(self):
        r = Run(self.CLEAN, SIM_AUTO_BOX_WEIGHT="1")
        self.near(r.end["box"], 1740, 2)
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
        self.assertEqual(r.at(80)["full"], 2.5)  # never raised by itself
        self.near(r.at(80)["litter"], 4.3, 0.01)  # it did count as a refill first
        self.undone(r)
        self.assertEqual(r.records[-1]["box"]["kind"], "none")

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

    AUTO = {"SIM_AUTO_FULL_LITTER": "1"}
    CLEAN = "3 2000 800\n20 0\n5 1500 300\n20 1680\n"  # box away, back empty

    def test_raised_with_the_switch_on_and_undone(self):
        r = Run(QUIET + self.ON + self.OFF, **self.AUTO)
        self.assertEqual(r.at(80)["full"], 4.4)
        self.undone(r)

    def test_raise_undone_when_put_down_with_a_deep_clean(self):
        for litter_g, full in ((2320, 2.5), (2700, 2.7)):
            level = 1680 + litter_g
            r = Run(QUIET + self.CLEAN + f"10 {level + 1980} 60\n60 {level + 1980}\n2 5000 300\n60 {level}\n", **self.AUTO)
            self.assertGreater(r.at(135)["full"], 4.2)
            self.near(r.end["full"], full, 0.11)
            self.near(r.end["litter"], litter_g / 1000, 0.01)

    def test_raises_undone_for_two_things(self):
        two = QUIET + self.ON + "2 6300 300\n60 6980\n"
        for first_off in (5980, 5000):
            r = Run(two + f"2 6300 300\n60 {first_off}\n" + self.OFF, **self.AUTO)
            self.assertEqual(r.end["full"], 2.5, first_off)
            self.near(r.end["litter"], 2.32, 0.33)

    def test_raise_undone_after_hours_but_not_days(self):
        for wait_s, full in ((10800, 2.5), (90000, 4.4)):
            r = Run(QUIET + self.ON + f"{wait_s} 5980\n" + self.OFF, **self.AUTO)
            self.assertEqual(r.end["full"], full, wait_s)

    def test_raise_stays_for_real_litter(self):
        for after in ("40 5700 80\n60 5830\n", "40 5300 80\n60 5600\n"):  # scooped out 150 g, 380 g
            r = Run(QUIET + self.ON + after, **self.AUTO)
            self.assertEqual((r.end["visits"], r.end["full"]), (0, 4.4))

    def test_full_set_by_hand_since_stays(self):
        r = Run(QUIET + self.ON + "press Set Full Litter Weight\n10800 5980\n" + self.OFF, **self.AUTO)
        self.near(r.end["full"], 4.3, 0.01)

    def test_raise_stays_after_a_deep_clean(self):
        r = Run(QUIET + self.ON + self.CLEAN + "10 5980 60\n60 5980\n2 5000 300\n60 4000\n", **self.AUTO)
        self.assertEqual((r.end["visits"], r.end["full"]), (0, 4.4))

    def test_raise_stays_after_calibrating(self):
        r = Run(QUIET + self.ON + Minor.CALIBRATE.removeprefix(QUIET).replace("60 4000", "60 5980") + self.OFF, **self.AUTO)
        self.assertIn("New coefficient", r.log)
        self.assertEqual(r.end["full"], 4.4)

    def test_raise_stays_when_little_comes_off(self):
        r = Run(QUIET + "2 4600 300\n60 4720\n40 4420 80\n60 4460\n", **self.AUTO)
        self.assertEqual(r.end["full"], 3.1)

    def test_raise_stays_while_the_box_is_away(self):
        r = Run(QUIET + self.ON + "10800 5980\n3 2000 800\n90 0\n", **self.AUTO)
        self.assertEqual(r.end["full"], 4.4)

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


class Lid(SimTest):
    """Lid taken off, box moved off the plate, and returned with the lid back on or still off."""

    LID_OFF = "2 6000 300\n20 3509\n"

    def after(self, away_s, back, visits, waste, litter, tare_g):
        r = Run(QUIET + self.LID_OFF + f"{away_s} 0\n5 1500 300\n" + back)
        self.assertEqual((r.end["visits"], r.end["waste"], r.end["open"]), (visits, waste, 0), away_s)
        self.near(r.end["litter"], litter, 0.02)
        self.near(r.end["tare_g"], tare_g)

    def test_back_with_lid_on(self):
        for away_s in (20, 180):  # in the same event, and after it ended
            self.after(away_s, "60 4000\n", 3, 90, 2.0, 4000)

    def test_back_with_lid_on_then_lifted(self):
        self.after(20, "60 4000\n2 6000 300\n300 3509\n", 3, 90, 2.0, 3509)

    def test_scooped_back_with_lid_on(self):
        for away_s in (20, 180):
            self.after(away_s, "60 3850\n", 0, 0, 2.17, 3850)

    def test_back_without_lid(self):
        for away_s in (20, 180):
            self.after(away_s, "60 3509\n", 3, 90, 2.0, 3509)

    def test_cat_after_back_with_lid_on(self):
        self.after(180, "120 4000\n" + CAT_IN + "200 4030\n", 4, 120, 2.0, 4030)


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
