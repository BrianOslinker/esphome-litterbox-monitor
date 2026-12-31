// Setting the box up: the rules of box_setup.h, then a box that is being set up.
#undef NDEBUG
#include <cassert>
#include <initializer_list>

#include "test_box.h"

// ---- The rules ----

static bool about(float a, float b) { return fabsf(a - b) < 1e-4f; }

static void carried() {
  // The box stands at 81000 counts; those are 3.18 kg over the new zero.
  assert(about(carried_tare_kg({1000, 20000}, {1500, 25000}, 4.0f), 3.18f));
  // A cell wired the other way round counts down: the box stands at -79000.
  assert(about(carried_tare_kg({1000, -20000}, {1500, -25000}, 4.0f), 3.22f));
  // Rewired in between, or nothing new: still the same counts.
  assert(about(carried_tare_kg({1000, 20000}, {161000, -20000}, 4.0f), 4.0f));
  assert(about(carried_tare_kg({1000, 20000}, {1000, 20000}, 4.0f), 4.0f));
  // Never calibrated: the old tare is a number of counts, not a weight.
  assert(carried_tare_kg({0, 1}, {1500, 25000}, 12345.0f) == 0.0f);
}

static void good() {
  assert(!calibrated({0, 1}) && calibrated({0, 20000}) && calibrated({0, -20000}));
  assert(good_calibration({81000, 20000}) && good_calibration({81000, -20000}) && good_calibration({-5, 1000}));
  for (float per_kg : {999.0f, -999.0f, 0.0f, 1.0f, NAN, INFINITY, -INFINITY}) assert(!good_calibration({81000, per_kg}));
  for (float zero : {NAN, INFINITY, -INFINITY}) assert(!good_calibration({zero, 20000}));
}

static void hold_ends() {
  const auto all = {PowerUp::UNCHANGED, PowerUp::SCOOPED, PowerUp::HEAVIER, PowerUp::OCCUPIED, PowerUp::LID_OFF, PowerUp::BOX_AWAY};
  // Finish
  assert(judge_hold_end(PowerUp::UNCHANGED, false, false) == HoldEnd::SAME);
  assert(judge_hold_end(PowerUp::SCOOPED, false, false) == HoldEnd::SCOOPED);
  assert(judge_hold_end(PowerUp::HEAVIER, false, false) == HoldEnd::UNKNOWN);
  // Confirmed: it is the box. The doubt is for the cat that may have been in it all the same.
  for (bool doubt : {false, true}) assert(judge_hold_end(PowerUp::OCCUPIED, false, false, doubt) == HoldEnd::DOUBT);
  // Refused before it gets here; if not, nothing is made of them.
  assert(judge_hold_end(PowerUp::LID_OFF, false, false) == HoldEnd::UNKNOWN_KEEP_TARE);
  assert(judge_hold_end(PowerUp::BOX_AWAY, false, false) == HoldEnd::UNKNOWN_KEEP_TARE);
  // The hold began in doubt: lighter than what stood there then says nothing.
  assert(judge_hold_end(PowerUp::SCOOPED, false, false, true) == HoldEnd::UNKNOWN);
  assert(judge_hold_end(PowerUp::HEAVIER, false, false, true) == HoldEnd::UNKNOWN);
  assert(judge_hold_end(PowerUp::LID_OFF, false, false, true) == HoldEnd::UNKNOWN);
  assert(judge_hold_end(PowerUp::UNCHANGED, false, false, true) == HoldEnd::SAME);
  // Timed out
  for (bool doubt : {false, true}) {
    assert(judge_hold_end(PowerUp::UNCHANGED, false, true, doubt) == HoldEnd::SAME);
    assert(judge_hold_end(PowerUp::UNCHANGED, true, true, doubt) == HoldEnd::DOUBT);
    for (bool fresh : {false, true}) {
      assert(judge_hold_end(PowerUp::SCOOPED, fresh, true, doubt) == HoldEnd::DOUBT);
      assert(judge_hold_end(PowerUp::HEAVIER, fresh, true, doubt) == HoldEnd::DOUBT);
      assert(judge_hold_end(PowerUp::OCCUPIED, fresh, true, doubt) == HoldEnd::DOUBT_KEEP_TARE);
      assert(judge_hold_end(PowerUp::LID_OFF, fresh, true, doubt) == HoldEnd::DOUBT);
      assert(judge_hold_end(PowerUp::BOX_AWAY, fresh, true, doubt) == HoldEnd::UNKNOWN_KEEP_TARE);
    }
  }
  // A first calibration, or the empty box weighed: the old tare says nothing.
  for (PowerUp level : all) assert(judge_hold_end(level, true, false) == HoldEnd::START_OVER);
}

static void finish_rules() {
  const auto answer = [](PowerUp what, float delta_g, bool fresh = false, bool sure = false, bool steady = true) {
    return judge_finish({steady, what, 4.0f + delta_g / 1000.0f, delta_g}, fresh, sure);
  };
  assert(answer(PowerUp::UNCHANGED, 5) == HoldAnswer::OK);
  for (PowerUp what : {PowerUp::SCOOPED, PowerUp::HEAVIER, PowerUp::OCCUPIED}) {
    assert(answer(what, -21) == HoldAnswer::CHANGED);
    assert(answer(what, -21, false, true) == HoldAnswer::OK && answer(what, -21, true) == HoldAnswer::OK);
  }
  assert(answer(PowerUp::LID_OFF, -491, false, true) == HoldAnswer::LID_OFF);
  assert(answer(PowerUp::LID_OFF, -491, true) == HoldAnswer::OK);
  // In doubt: also when nothing changed, the weight may still be on.
  const Level same{true, PowerUp::UNCHANGED, 4.0f, 0.0f};
  assert(judge_finish(same, false, false, true) == HoldAnswer::CHANGED);
  assert(judge_finish(same, false, true, true) == HoldAnswer::OK && judge_finish(same, true, false, true) == HoldAnswer::OK);
  // ...and a lid's weight less may be the box after a weight.
  const Level lighter{true, PowerUp::LID_OFF, 4.0f, -491.0f};
  assert(judge_finish(lighter, false, false, true) == HoldAnswer::CHANGED && judge_finish(lighter, false, true, true) == HoldAnswer::OK);
  for (bool any : {false, true}) {
    assert(answer(PowerUp::BOX_AWAY, -4000, any, any) == HoldAnswer::BOX_AWAY);
    assert(answer(PowerUp::BOX_AWAY, NAN, any, any, false) == HoldAnswer::BOX_AWAY);
    assert(answer(PowerUp::UNCHANGED, 0, any, any, false) == HoldAnswer::MOVING);
  }
}

static void limits() {
  for (float kg : {0.0f, 1.0f, 5.4f, 20.0f}) assert(good_cat_kg(kg));
  for (float kg : {0.999f, 20.001f, -1.0f, 5400.0f, NAN, INFINITY}) assert(!good_cat_kg(kg));
  for (float g : {500.0f, 1680.0f, 5000.0f}) assert(good_box_g(g));
  for (float g : {499.9f, 5000.1f, 5400.0f, 0.0f, 1.68f, NAN, INFINITY}) assert(!good_box_g(g));
  for (float g : {0.0f, 491.0f, 2000.0f}) assert(good_lid_g(g));
  for (float g : {-0.1f, 2000.1f, 5400.0f, NAN, INFINITY}) assert(!good_lid_g(g));
}

static void test_rules() { carried(), good(), hold_ends(), finish_rules(), limits(); }

// ---- A box ----

static constexpr float WEIGHT_G = 2000;

/** Calibrated, clean, one cat known, one visit counted, and a setup under way. */
static void held(Box &b) {
  if (b.box.calibration().valid()) {
    b.counts_per_kg = 20000;
  } else {
    b.calibrate();
  }
  b.at(LEVEL_G, 20);
  b.box.reset_clean();
  b.box.set_cat_weight(0, CAT_G / 1000);
  b.at(LEVEL_G, 60);
  b.visit(LEVEL_G, 40);
  b.at(LEVEL_G + 40, 150);
  NEAR((int) b.box.setup_start(), (int) HoldAnswer::OK, 0);
}
static constexpr float STANDS_G = LEVEL_G + 40;

static void box_off(Box &b, float from = STANDS_G) { b.at(from + 300, 1, 300), b.at(0, 10); }
static void box_on(Box &b, float to) { b.at(to - 1000, 2, 300), b.at(to, 20); }
static HoldAnswer finish(Box &b, float level, bool sure, float s = 15) {
  b.box.setup_finish(sure);
  b.at(level, s);
  NEAR(b.box.setup_finishing(), false, 0);
  return b.box.setup_answer();
}
static void totals(Box &b, float waste, float visits, float litter_g) {
  NEAR(b.waste.state, waste, 3);
  NEAR(b.visits.state, visits, 0);
  NEAR(b.litter.state, litter_g / 1000, 0.012);
}
static void unknown(Box &b) {
  UNKNOWN(b.waste.state);
  UNKNOWN(b.visits.state);
  UNKNOWN(b.litter.state);
}
#define ANSWER(call, is) NEAR((int) (call), (int) HoldAnswer::is, 0)

static void test_known_weight_is_no_clean() {
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  b.at(WEIGHT_G, 60);
  b.at(0, 10);
  box_on(b, STANDS_G);
  totals(b, 40, 1, LEVEL_G - BOX_G);
  ANSWER(finish(b, STANDS_G, false), OK);
  NEAR(b.box.setting_up(), false, 0);
  totals(b, 40, 1, LEVEL_G - BOX_G);
  b.visit(STANDS_G, 30);
  b.at(STANDS_G + 30, 60);
  totals(b, 70, 2, LEVEL_G - BOX_G);
}

static void test_not_during_a_visit() {
  Box b(ESP_RST_POWERON);
  held(b);
  ANSWER(finish(b, STANDS_G, false), OK);
  b.at(STANDS_G, 20);
  b.at(STANDS_G + 2500, 0.3);
  b.at(STANDS_G + CAT_G, 20, 15);
  ANSWER(b.box.setup_start(), VISIT_OPEN);
  NEAR(b.box.setting_up(), false, 0);
}

/** Until it is calibrated the scale counts as silent, and after a silence lighter is no scoop. */
static void calibrated_before() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  b.shut_down();
}

static void test_scooped_only_if_sure() {
  calibrated_before();
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  box_on(b, LEVEL_G - 200);
  ANSWER(finish(b, LEVEL_G - 200, false), CHANGED);
  NEAR(b.box.setting_up(), true, 0);
  ANSWER(finish(b, LEVEL_G - 200, true), OK);
  totals(b, 0, 0, LEVEL_G - 200 - BOX_G);
  b.visit(LEVEL_G - 200, 30);
  b.at(LEVEL_G - 170, 60);
  totals(b, 30, 1, LEVEL_G - 200 - BOX_G);
}

static void test_answers() {
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  ANSWER(finish(b, 0, true), BOX_AWAY);
  box_on(b, STANDS_G);
  b.at(STANDS_G + 200, 0.5), b.at(STANDS_G - 200, 0.5);
  b.box.setup_finish(true);
  for (int i = 0; i < 9; i++) b.at(STANDS_G + 200, 0.5), b.at(STANDS_G - 200, 0.5);
  NEAR(b.box.setup_finishing(), true, 0);
  for (int i = 0; i < 6; i++) b.at(STANDS_G + 200, 0.5), b.at(STANDS_G - 200, 0.5);
  ANSWER(b.box.setup_answer(), MOVING);
  NEAR(b.box.setting_up(), true, 0);
}

/** Left with the known weight on, nobody knows what the box weighs: no clean until a cat was in. */
static void left_with_the_weight(Box &b, float g = WEIGHT_G) {
  held(b);
  box_off(b);
  b.at(g, 820);
  NEAR(b.box.setting_up(), true, 0);
  b.at(g, 80);
  NEAR(b.box.setting_up(), false, 0);
  NEAR(b.box.setup_doubt(), true, 0);
  unknown(b);
}

static void test_left_with_the_weight_on() {
  Box b(ESP_RST_POWERON);
  left_with_the_weight(b);
  b.at(0, 10);
  box_on(b, LEVEL_G);
  b.at(LEVEL_G, 150);
  unknown(b);
  b.scoop(LEVEL_G, LEVEL_G - 150);
  b.at(LEVEL_G - 150, 60);
  unknown(b);
  NEAR(b.box.last_visit() != 0, true, 0);
  b.visit(LEVEL_G - 150, 30);
  b.at(LEVEL_G - 120, 150);
  NEAR(b.box.setup_doubt(), false, 0);
  unknown(b);
  b.scoop(LEVEL_G - 120, LEVEL_G - 300);
  b.at(LEVEL_G - 300, 60);
  totals(b, 0, 0, LEVEL_G - 300 - BOX_G);
}

static void test_touched_lasts_longer() {
  Box b(ESP_RST_POWERON);
  held(b);
  b.at(STANDS_G, 800);
  ANSWER(b.box.setup_start(), OK);
  b.at(STANDS_G, 800);
  NEAR(b.box.setting_up(), true, 0);
  b.at(STANDS_G, 60);
  NEAR(b.box.setting_up(), false, 0);
  totals(b, 40, 1, LEVEL_G - BOX_G);
}

static void test_doubt_ends_with_a_reset() {
  Box b(ESP_RST_POWERON);
  left_with_the_weight(b);
  b.at(0, 10);
  box_on(b, LEVEL_G);
  b.box.reset_clean();
  b.at(LEVEL_G, 5);
  NEAR(b.box.setup_doubt(), false, 0);
  totals(b, 0, 0, LEVEL_G - BOX_G);
}

static void test_no_reset_during_it() {
  Box b(ESP_RST_POWERON);
  held(b);
  b.box.reset_clean();
  b.at(STANDS_G, 20);
  totals(b, 40, 1, LEVEL_G - BOX_G);
}

/** The next setup begins in doubt: an unchanged weight says nothing either. */
static void test_in_doubt_even_the_same_must_be_sure() {
  Box b(ESP_RST_POWERON);
  left_with_the_weight(b, 3500);  // over half a cat lighter than the box, and the box could be one
  ANSWER(b.box.setup_start(), OK);
  ANSWER(finish(b, 3500, false), CHANGED);
  b.at(0, 10);
  box_on(b, LEVEL_G);
  ANSWER(finish(b, LEVEL_G, true), OK);
  NEAR(b.box.setup_doubt(), false, 0);
  unknown(b);
  b.at(LEVEL_G, 30);
  b.scoop(LEVEL_G, LEVEL_G - 150);
  b.at(LEVEL_G - 150, 60);
  totals(b, 0, 0, LEVEL_G - 150 - BOX_G);
}

/** A cat may have got in after the user walked away: its leaving is no scoop. */
static void test_left_with_a_cat_in() {
  Box b(ESP_RST_POWERON);
  held(b);
  b.at(STANDS_G, 800);
  b.at(STANDS_G + 2500, 0.3);
  for (int i = 0; i < 100; i++) b.at(STANDS_G + CAT_G, 1, i % 4 ? 3 : 60);
  b.at(STANDS_G + 30, 100);
  NEAR(b.box.setting_up(), false, 0);
  unknown(b);
  b.visit(STANDS_G + 30, 30);
  b.at(STANDS_G + 60, 60);
  NEAR(b.box.setup_doubt(), false, 0);
}

static void test_a_calibration_keeps_the_box() {
  Box b(ESP_RST_POWERON);
  held(b);
  const uint32_t count = b.box.calibration_count();
  NEAR(b.box.set_calibration(0, 999), false, 0);
  NEAR(b.box.set_calibration(NAN, 20000), false, 0);
  NEAR(b.box.calibration_count() - count, 0, 0);
  const auto was = b.box.calibration();
  NEAR(b.box.set_calibration(was.zero_counts + 1000, was.counts_per_kg), true, 0);  // reads 50 g less
  NEAR(b.box.calibration_count() - count, 1, 0);
  b.at(STANDS_G, 20);
  ANSWER(finish(b, STANDS_G, false), OK);
  totals(b, 40, 1, LEVEL_G - BOX_G);
}

static void test_a_new_box() {
  Box b(ESP_RST_POWERON);
  b.counts_per_kg = 20000;
  b.at(3000, 20, 0.2f);
  ANSWER(b.box.setup_start(), OK);
  UNKNOWN(b.box.on_scale_kg());
  NEAR(b.box.set_calibration(0, 20000), true, 0);
  b.at(WEIGHT_G, 20);
  NEAR(b.box.on_scale_kg(), 2, 0.001);
  NEAR(b.box.set_empty_box(499, true), false, 0);
  b.at(1700, 20);
  NEAR(b.box.set_empty_box(1700, true), true, 0);
  NEAR(b.box_g.state, 1700, 0);
  totals(b, 0, 0, 0);
  b.at(LEVEL_G, 20);
  ANSWER(finish(b, LEVEL_G, false), OK);
  totals(b, 0, 0, LEVEL_G - 1700);
}

static void test_an_empty_box_typed_in() {
  Box b(ESP_RST_POWERON);
  held(b);
  ANSWER(finish(b, STANDS_G, false), OK);
  NEAR(b.box.set_empty_box(1700, true), false, 0);  // measured, without a setup
  NEAR(b.box_g.state, BOX_G, 0);
  NEAR(b.box.set_empty_box(1700, false), true, 0);
  totals(b, 40, 1, LEVEL_G - 1700);
}

static void test_a_cats_weight_waits_for_the_visit() {
  Box b(ESP_RST_POWERON);
  held(b);
  ANSWER(finish(b, STANDS_G, false), OK);
  b.at(STANDS_G, 30);
  b.at(STANDS_G + 2500, 0.3);
  b.at(STANDS_G + CAT_G, 20, 15);
  b.box.set_cat_weight(0, 5.0f);
  NEAR(b.cats[0]->state, CAT_G / 1000, 0.05);
  b.at(STANDS_G + CAT_G, 20, 15);
  b.at(STANDS_G + 2500, 0.3);
  b.at(STANDS_G + 30, 60);
  NEAR(b.visits.state, 2, 0);
  NEAR(b.cats[0]->state, 5, 0.001);
}

static void test_lighter_after_a_silence_is_no_scoop() {
  Box b(ESP_RST_POWERON);
  held(b);
  b.silent(20);
  box_off(b);
  box_on(b, LEVEL_G - 200);
  ANSWER(finish(b, LEVEL_G - 200, true), OK);
  unknown(b);
}

static void test_started_with_the_box_just_lifted() {
  Box b(ESP_RST_POWERON);
  held(b);
  ANSWER(finish(b, STANDS_G, false), OK);
  b.at(STANDS_G, 60);
  b.at(STANDS_G + 300, 1, 300), b.at(0, 6);
  ANSWER(b.box.setup_start(), OK);
  b.at(WEIGHT_G, 60);
  b.at(0, 10);
  box_on(b, LEVEL_G - 200);
  b.at(LEVEL_G - 200, 150);
  totals(b, 40, 1, LEVEL_G - BOX_G);
}

/** The box is off already when it starts: nothing to weigh, and a calibration begins like that. */
static void test_started_with_the_box_off_since_the_start() {
  for (auto why : {ESP_RST_SW, ESP_RST_POWERON}) {
    {
      Box b(ESP_RST_POWERON);
      held(b);
      ANSWER(finish(b, STANDS_G, false), OK);
      b.at(STANDS_G, 60);
      if (why == ESP_RST_SW) b.shut_down();
    }
    if (why == ESP_RST_POWERON) power_cut();
    Box b(why);
    b.counts_per_kg = 20000;
    b.at(0, 60);
    ANSWER(b.box.setup_start(), OK);
    b.at(WEIGHT_G, 60);
    b.at(0, 10);
    box_on(b, STANDS_G);
    ANSWER(finish(b, STANDS_G, false), OK);
    b.at(STANDS_G, 60);
    // After a power cut nobody saw what went on, as with a box that was away.
    if (why == ESP_RST_SW) {
      totals(b, 40, 1, LEVEL_G - BOX_G);
    } else {
      unknown(b);
    }
  }
}

/** Heavy but no cat it knows, digging since the box came back, so the tracker still says "away". */
static void test_not_with_an_unknown_cat_in_it() {
  Box b(ESP_RST_POWERON);
  held(b);
  ANSWER(finish(b, STANDS_G, false), OK);
  b.at(STANDS_G, 60);
  box_off(b);
  for (int i = 0; i < 10; i++) b.at(STANDS_G + 1800, 0.5, 300), b.at(STANDS_G + 1200, 0.5, 300);
  NEAR(get_box_monitor().absent(), true, 0);
  ANSWER(b.box.setup_start(), VISIT_OPEN);
}

/** Its first calibration alone, or the empty box weighed again: the totals start over. */
static void test_the_first_calibration_starts_over() {
  Box b(ESP_RST_POWERON);
  b.counts_per_kg = 20000;
  b.at(0, 20, 0.2f);
  ANSWER(b.box.setup_start(), OK);
  NEAR(b.box.set_calibration(0, 20000), true, 0);
  b.at(0, 5);
  box_on(b, LEVEL_G);
  ANSWER(finish(b, LEVEL_G, false), OK);
  totals(b, 0, 0, LEVEL_G - BOX_G);
}
static void test_the_empty_box_weighed_starts_over() {
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  box_on(b, 1600);
  NEAR(b.box.set_empty_box(1600, true), true, 0);
  box_on(b, LEVEL_G + 500);
  ANSWER(finish(b, LEVEL_G + 500, false), OK);
  totals(b, 0, 0, LEVEL_G + 500 - 1600);
}

/** Moved just before the time ran out, then taken off while it still counts as activity. */
/** Activity from the box put back is still on, so nothing opens an event by itself. */
static void test_a_cat_right_after_nothing_changed() {
  Box b(ESP_RST_POWERON);
  held(b);
  const float before = b.cats[1]->state;
  box_off(b);
  b.at(STANDS_G - 1000, 2, 300), b.at(STANDS_G, 1);
  b.box.setup_finish(false);
  b.at(STANDS_G, 6);
  NEAR(b.box.setting_up(), false, 0);
  b.visit(STANDS_G, 30);
  b.at(STANDS_G + 30, 60);
  NEAR(b.cats[1]->state, before + 1, 0);
}

/** The step that waits has lost its zero: finished, it would store nan. */
static void test_a_calibration_saved_during_a_step() {
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  b.box.calibrate_tare();
  b.at(0, 8);
  NEAR(b.box.calibration_tared(), true, 0);
  b.box.calibrate_weight(1);
  const auto cal = b.box.calibration();
  NEAR(b.box.set_calibration(cal.zero_counts, cal.counts_per_kg), true, 0);
  b.at(1000, 60);
  NEAR(b.box.calibration().counts_per_kg, cal.counts_per_kg, 0.01);
}

static void test_the_weight_taken_off_right_after() {
  Box b(ESP_RST_POWERON);
  held(b);
  box_off(b);
  b.at(WEIGHT_G, 810);
  for (int i = 0; i < 40 && b.box.setting_up(); i++) b.at(WEIGHT_G + 200, 0.5), b.at(WEIGHT_G - 200, 0.5);
  for (int i = 0; i < 100 && b.box.setting_up(); i++) b.at(WEIGHT_G, 0.1);
  NEAR(b.box.setting_up(), false, 0);
  b.at(WEIGHT_G, 1.5);
  b.at(0, 10);
  box_on(b, LEVEL_G);
  b.at(LEVEL_G, 20);
  unknown(b);
  b.visit(LEVEL_G, 30);
  b.at(LEVEL_G + 30, 60);
  NEAR(b.box.setup_doubt(), false, 0);
  NEAR(b.cats[1]->state, 2, 0);
}

// ---- The buttons that take a setting from the scale ----

static void test_the_empty_box_is_weighed_once_still() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  b.at(4000, 20);
  for (int i = 0; i < 4; i++) b.at(4300, 0.5f), b.at(3700, 0.5f);  // a hand on it
  b.box_g.change(1234);
  b.box.weigh_empty_box();
  NEAR(b.box_g.state, 1234, 0);
  b.at(4000, 8);
  NEAR(b.box_g.state, 4000, 1);
}
static void test_a_box_that_never_rests_is_not_weighed() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  b.box_g.change(1234);
  b.at(4000, 5);
  b.at(4300, 0.5f);
  b.box.weigh_empty_box();
  for (int i = 0; i < 12; i++) b.at(4300, 0.5f), b.at(3700, 0.5f);
  NEAR(b.box_g.state, 1234, 0);
  b.at(4000, 20);
  NEAR(b.box_g.state, 1234, 0);
}
static void test_no_empty_box_weighs_that() {
  for (float g : {0.0f, 280.0f, 10100.0f}) {
    Box b(ESP_RST_POWERON);
    b.calibrate();
    b.box_g.change(1234);
    b.at(g, 20);
    b.box.weigh_empty_box();
    b.at(g, 1);
    NEAR(b.box_g.state, 1234, 0);
  }
}
static void test_the_litter_in_it_is_a_full_box() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  b.box_g.change(1500);
  b.at(6240, 20);
  b.box.reset_clean();
  b.at(6240, 5);
  b.full.change(9);
  b.box.setup_start();
  b.box.take_as_full();
  NEAR(b.full.state, 9, 0);  // not while it is being set up
  b.box.setup_finish(false);
  b.at(6240, 10);
  b.box.take_as_full();
  NEAR(b.full.state, 4.7f, 0.001f);
}
static void test_no_litter_is_no_full_box() {
  Box b(ESP_RST_POWERON);
  b.full.change(9);
  b.box.take_as_full();  // unknown
  NEAR(b.full.state, 9, 0);
  b.calibrate();
  b.box_g.change(6230);
  b.at(6240, 20);
  b.box.reset_clean();
  b.at(6240, 5);
  b.box.take_as_full();  // 0.01 kg
  NEAR(b.full.state, 9, 0);
}

int main() {
  const Test tests[] = {
      T(rules), T(known_weight_is_no_clean), T(not_during_a_visit), T(scooped_only_if_sure), T(answers),
      T(left_with_the_weight_on), T(touched_lasts_longer), T(doubt_ends_with_a_reset), T(no_reset_during_it),
      T(in_doubt_even_the_same_must_be_sure), T(left_with_a_cat_in), T(a_calibration_keeps_the_box), T(a_new_box),
      T(an_empty_box_typed_in), T(a_cats_weight_waits_for_the_visit),
      T(lighter_after_a_silence_is_no_scoop), T(started_with_the_box_just_lifted),
      T(started_with_the_box_off_since_the_start), T(not_with_an_unknown_cat_in_it), T(the_first_calibration_starts_over),
      T(the_empty_box_weighed_starts_over), T(a_cat_right_after_nothing_changed),
      T(a_calibration_saved_during_a_step), T(the_weight_taken_off_right_after),
      T(the_empty_box_is_weighed_once_still), T(a_box_that_never_rests_is_not_weighed), T(no_empty_box_weighs_that),
      T(the_litter_in_it_is_a_full_box), T(no_litter_is_no_full_box),
  };
  return run_tests(tests);
}
