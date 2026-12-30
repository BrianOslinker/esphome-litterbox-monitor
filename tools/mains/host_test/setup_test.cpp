// box_setup.h: what a new calibration does to what the box already knew.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "box_setup.h"
using namespace box;

static bool near(float a, float b) { return fabsf(a - b) < 1e-4f; }

static void carried() {
  // The box stands at 81000 counts; those are 3.18 kg over the new zero.
  assert(near(carried_tare_kg({1000, 20000}, {1500, 25000}, 4.0f), 3.18f));
  // A cell wired the other way round counts down: the box stands at -79000.
  assert(near(carried_tare_kg({1000, -20000}, {1500, -25000}, 4.0f), 3.22f));
  // Rewired in between, or nothing new: still the same counts.
  assert(near(carried_tare_kg({1000, 20000}, {161000, -20000}, 4.0f), 4.0f));
  assert(near(carried_tare_kg({1000, 20000}, {1000, 20000}, 4.0f), 4.0f));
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

static void finish() {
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
  static_assert(CATS == 5, "");
  for (float kg : {0.0f, 1.0f, 5.4f, 20.0f}) assert(good_cat_kg(kg));
  for (float kg : {0.999f, 20.001f, -1.0f, 5400.0f, NAN, INFINITY}) assert(!good_cat_kg(kg));
  for (float g : {500.0f, 1680.0f, 5000.0f}) assert(good_box_g(g));
  for (float g : {499.9f, 5000.1f, 5400.0f, 0.0f, 1.68f, NAN, INFINITY}) assert(!good_box_g(g));
  for (float g : {0.0f, 491.0f, 2000.0f}) assert(good_lid_g(g));
  for (float g : {-0.1f, 2000.1f, 5400.0f, NAN, INFINITY}) assert(!good_lid_g(g));
}

int main() {
  carried(), good(), hold_ends(), finish(), limits();
  assert(!setup_hold().on && !setup_hold().fresh);
  assert(calibration_count() == 0);
  calibration_count()++;
  assert(calibration_count() == 1);
  puts("ALL OK");
}
