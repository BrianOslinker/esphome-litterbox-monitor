// What an event was, when it isn't simply a cat or a scoop.
#include "test_box.h"

static constexpr float LID_G = 491;

static void has(Box &b, float waste, float visits) {
  NEAR(b.waste.state, waste, 3);
  NEAR(b.visits.state, visits, 0);
}
/** Scooped, with a cat it knows. The switches for the automatic weights are off. */
static void ready(Box &b, float level = LEVEL_G) {
  b.at(level, 20);
  b.box.reset_clean();
  b.box.set_cat_weight(0, CAT_G / 1000);
  b.at(level, 60);
}
static void hand(Box &b, float level, float s) {
  for (int i = 0; i < s; i++) b.at(level + 200, 0.5), b.at(level + 400, 0.5);
}
static void refill(Box &b, float level, float to) {
  for (int i = 0; i < 15; i++) b.at(level + 400, 1), b.at(to, 1);
  b.at(to, 150);
}

static void test_what_no_cat_left_is_no_waste() {
  Box b(ESP_RST_POWERON);
  ready(b);
  for (int i = 0; i < 10; i++) b.at(LEVEL_G + 200, 1), b.at(LEVEL_G + 60, 1);
  b.at(LEVEL_G + 60, 60);
  has(b, 0, 0);
  b.visit(LEVEL_G + 60, 40);
  has(b, 40, 1);
}

// ---- A visit that ends too light ----

static void test_too_light_and_back_again() {
  Box b(ESP_RST_POWERON);
  ready(b);
  b.visit(LEVEL_G, -1200);
  has(b, 0, 0);
  b.at(LEVEL_G - 1200, 100);
  refill(b, LEVEL_G - 1200, LEVEL_G + 50);  // what the cat left shows only now
  NEAR(b.litter.state, (LEVEL_G - BOX_G) / 1000, 0.01);  // no 1250 g refill
  b.visit(LEVEL_G + 50, 40);
  NEAR(b.visits.state, 1, 0);
}

// ---- A refill, and the weight it raised ----

static void test_a_refill_that_comes_off_again() {
  Box b(ESP_RST_POWERON);
  b.box.set_auto_full_litter(true);
  ready(b);
  b.visit(LEVEL_G, 60);
  refill(b, LEVEL_G + 60, LEVEL_G + 1060);
  NEAR(b.litter.state, 4.56, 0.01);
  NEAR(b.full.state, 4.6, 0.01);
  refill(b, LEVEL_G + 1060, LEVEL_G + 60);
  NEAR(b.litter.state, 3.5, 0.01);
  NEAR(b.full.state, 4.0, 0.01);
  has(b, 60, 1);
}
static void test_full_litter_stays_without_the_switch() {
  Box b(ESP_RST_POWERON);
  ready(b);
  refill(b, LEVEL_G, LEVEL_G + 1000);
  NEAR(b.litter.state, 4.5, 0.01);
  NEAR(b.full.state, 4.0, 0);
}
static void deep_clean(Box &b, float box_g, float litter_g) {
  b.at(300, 1, 200);
  b.at(0, 60);
  b.at(box_g + 500, 1, 200);
  b.at(box_g, 60);
  for (int i = 0; i < 20; i++) b.at(box_g + litter_g + 400, 1), b.at(box_g + litter_g, 1);
  b.at(box_g + litter_g, 150);
}
static void test_a_deep_clean_weighs_the_box() {
  for (bool on : {false, true}) {
    Box b(ESP_RST_POWERON);
    b.box.set_auto_box_weight(on);
    ready(b);
    deep_clean(b, BOX_G + 40, 3000);
    NEAR(b.box_g.state, on ? BOX_G + 40 : BOX_G, 1);
    NEAR(b.litter.state, on ? 3.0 : 3.04, 0.01);
    has(b, 0, 0);
  }
}

// ---- The lid ----

static void test_the_lid_off_keeps_the_event_open() {
  Box b(ESP_RST_POWERON);
  b.lid.set(LID_G);
  ready(b);
  b.visit(LEVEL_G, 60);
  b.at(LEVEL_G + 60 - LID_G + 300, 1, 200);
  b.at(LEVEL_G + 60 - LID_G, 130);  // longer than the event timeout
  NEAR(b.box.in_use(), true, 0);
  b.at(LEVEL_G + 300, 1, 200);
  b.at(LEVEL_G + 60, 60);
  NEAR(b.box.in_use(), false, 0);
  has(b, 60, 1);  // no scoop of 491 g
}
static void test_the_lid_off_too_long() {
  Box b(ESP_RST_POWERON);
  b.lid.set(LID_G);
  ready(b);
  b.at(LEVEL_G - LID_G + 300, 1, 200);
  b.at(LEVEL_G - LID_G, 400);
  NEAR(b.box.in_use(), false, 0);
}

// ---- A scale that says nothing ----

static void test_a_dead_scale_says_so() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  ready(b);
  NEAR(b.binary[5].state, false, 0);
  b.silent(12);
  NEAR(b.binary[5].state, true, 0);
  b.at(LEVEL_G, 30, 0.2f);
  NEAR(b.binary[5].state, false, 0);
  b.at(LEVEL_G, 20, 0);  // the same value over and over
  NEAR(b.binary[5].state, true, 0);
}
static void test_uncalibrated_is_no_scale_problem() {
  Box b(ESP_RST_POWERON);
  ready(b);
  b.silent(30);
  NEAR(b.binary[5].state, false, 0);
}
static void test_what_changed_in_the_silence_is_no_scoop() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  ready(b);
  b.visit(LEVEL_G, 90);
  has(b, 90, 1);
  b.silent(30);
  for (int i = 0; i < 40; i++) b.at(LEVEL_G, 0.5), b.at(LEVEL_G + 30, 0.5);
  b.at(LEVEL_G, 200, 0.2f);
  has(b, 90, 1);
  b.visit(LEVEL_G, 30);  // counted from where the scale came back
  has(b, 120, 2);
}
static void test_silent_with_the_cat_in() {
  Box b(ESP_RST_POWERON);
  b.calibrate();
  ready(b);
  b.at(LEVEL_G + CAT_G, 30, 15);
  b.silent(60);
  has(b, 0, 0);
  b.at(LEVEL_G + 60, 60, 0.2f);  // what it left can't be told from the rest
  has(b, 0, 0);
}

// ---- The buttons ----

static void test_a_reset_waits_for_the_hand() {
  Box b(ESP_RST_POWERON);
  ready(b);
  hand(b, LEVEL_G + 50, 2);
  b.box.reset_clean();
  hand(b, LEVEL_G + 50, 3);
  b.at(LEVEL_G + 50, 60);
  has(b, 0, 0);
  NEAR(b.litter.state, (LEVEL_G + 50 - BOX_G) / 1000, 0.005);  // without the hand
}
static void test_a_reset_that_never_got_still() {
  Box b(ESP_RST_POWERON);
  ready(b);
  b.visit(LEVEL_G, 60);
  hand(b, LEVEL_G + 60, 2);
  b.box.reset_clean();
  hand(b, LEVEL_G + 60, 20);
  b.at(LEVEL_G + 60, 60);
  NEAR(b.waste.state, 60, 3);
}
static void test_scale_noise() {
  Box b(ESP_RST_POWERON);
  ready(b);
  b.box.measure_noise();
  b.at(LEVEL_G, 310, 0.5f);
  NEAR(b.text[3].state == "Done", true, 0);
  b.box.measure_noise();
  b.at(LEVEL_G, 30, 0.5f);
  b.at(LEVEL_G, 3, 200);
  NEAR(b.text[3].state == "Moved – press to retry", true, 0);
}

int main() {
  const Test tests[] = {
      T(what_no_cat_left_is_no_waste), T(too_light_and_back_again), T(a_refill_that_comes_off_again),
      T(full_litter_stays_without_the_switch), T(a_deep_clean_weighs_the_box), T(the_lid_off_keeps_the_event_open),
      T(the_lid_off_too_long), T(a_dead_scale_says_so), T(uncalibrated_is_no_scale_problem),
      T(what_changed_in_the_silence_is_no_scoop), T(silent_with_the_cat_in), T(a_reset_waits_for_the_hand),
      T(a_reset_that_never_got_still), T(scale_noise),
  };
  return run_tests(tests);
}
