// battery_remote.h: what the app may ask of the box while it sleeps.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "battery_remote.h"
using namespace battery;

static void ids() {
  char buf[9];
  assert(order_id("1f2e3d4c") == 0x1f2e3d4cu && order_id("0000000a") == 10);
  for (const char *bad : {"", "1f2e3d4", "1f2e3d4c5", "1F2E3D4C", "1f2e3d4g", "-f2e3d4c"}) assert(order_id(bad) == 0);
  assert(order_id(nullptr) == 0);
  assert(strcmp(order_id_str(0x0f2e3d4cu, buf), "0f2e3d4c") == 0 && order_id_str(0, buf) == nullptr);
  assert(is_new_order(5, 0) && is_new_order(5, 4) && !is_new_order(5, 5) && !is_new_order(0, 5));
  assert(order_result_str(0) == nullptr && order_result_str(9) == nullptr);
  assert(strcmp(order_result_str(1), "applied") == 0 && strcmp(order_result_str(2), "refused") == 0 &&
         strcmp(order_result_str(3), "changed") == 0);
}

static OrderResult one(const char *key, float v) {
  SettingsOrder o;
  o.take(key, v);
  return judge(o);
}

static void settings() {
  const auto YES = OrderResult::APPLIED, NO = OrderResult::REFUSED;
  assert(judge(SettingsOrder{}) == NO);
  assert(one("litter_full_kg", 4.6f) == YES && one("litter_full_kg", 0) == NO && one("litter_full_kg", 20.1f) == NO);
  assert(one("deep_clean_days", 7) == YES && one("deep_clean_days", 30) == YES);
  assert(one("deep_clean_days", 6) == NO && one("deep_clean_days", 31) == NO && one("deep_clean_days", 7.5f) == NO);
  assert(one("cat1_kg", 5.4f) == YES && one("cat2_kg", 7.1f) == YES);
  assert(one("cat1_kg", 0) == NO && one("cat1_kg", 5400) == NO && one("cat1_kg", NAN) == NO && one("cat2_kg", -5) == NO);
  assert(one("cat3_kg", 5) == NO && one("empty_box_g", 1680) == NO);
  assert(one("box_g", 1690) == YES && one("lid_g", 491) == YES && one("lid_g", 0) == YES);  // 0: no lid
  assert(one("box_g", 0) == NO && one("box_g", 1.69f) == NO && one("lid_g", -1) == NO && one("lid_g", 2001) == NO);
  // One bad value refuses the good ones with it.
  SettingsOrder o;
  o.take("litter_full_kg", 4.6f);
  o.take("cat1_kg", 5400);
  assert(judge(o) == NO);
  SettingsOrder all;
  all.take("litter_full_kg", 4.6f), all.take("deep_clean_days", 21), all.take("cat2_kg", 7.1f);
  assert(judge(all) == YES && all.litter_full_kg == 4.6f && all.deep_clean_days == 21 && all.cat_kg[1] == 7.1f);
  assert(std::isnan(all.cat_kg[0]));  // not asked for: left as it is
  assert(all.auto_box_weight < 0 && all.auto_full_litter < 0);
  // The two switches. Off is an order too, and only true or false will do.
  for (bool on : {false, true}) {
    SettingsOrder s;
    s.take_bool("auto_box_weight", on);
    assert(judge(s) == YES && s.auto_box_weight == on && s.auto_full_litter < 0);
    SettingsOrder t;
    t.take_bool("auto_full_litter", on);
    assert(judge(t) == YES && t.auto_full_litter == on && t.auto_box_weight < 0);
  }
  assert(one("auto_box_weight", 1) == NO && one("auto_full_litter", 0) == NO);
  SettingsOrder wrong;
  wrong.take_bool("auto_box_weight", true), wrong.take_bool("litter_full_kg", true);
  assert(judge(wrong) == NO);
}

static void cleans() {
  const auto YES = OrderResult::APPLIED, NO = OrderResult::REFUSED, SINCE = OrderResult::CHANGED;
  assert(clean_of("scoop") == Clean::SCOOP && clean_of("deep_clean") == Clean::DEEP_CLEAN);
  assert(clean_of("wash") == Clean::NONE && clean_of(nullptr) == Clean::NONE);
  CleanOrder scoop;
  assert(judge_scoop(scoop, 3, 146) == NO);
  scoop.visits = 3, scoop.waste_g = 146;
  assert(judge_scoop(scoop, 3, 146.4f) == YES);
  assert(judge_scoop(scoop, 4, 180) == SINCE);     // a visit came first
  assert(judge_scoop(scoop, 4, 146) == SINCE);     // one that left nothing
  assert(judge_scoop(scoop, 0, 0) == SINCE);       // the box noticed the scoop after all
  assert(judge_scoop(scoop, NAN, NAN) == SINCE);
  CleanOrder deep;
  const uint32_t t = 1798000000;
  assert(judge_deep_clean(deep, t, 0) == NO);
  deep.at = t;
  assert(judge_deep_clean(deep, t + 3600, 0) == YES && judge_deep_clean(deep, t + 3600, t - 86400) == YES);
  assert(judge_deep_clean(deep, t + 3600, t + 60) == SINCE);  // noticed since
  assert(judge_deep_clean(deep, t - 3600, 0) == NO);          // from the future
  assert(judge_deep_clean(deep, 0, 0) == YES && judge_deep_clean(deep, 40, 0) == YES);  // the box's clock isn't set
}

static void hold() {
  const uint32_t H = 3600000;
  assert(!hold_over(false, 2 * H, 0, H) && !hold_over(true, H - 1, 0, H) && hold_over(true, H, 0, H));
  assert(!hold_over(true, 1000, UINT32_MAX - 1000, H));  // millis() wrapped
}

int main() {
  ids(), settings(), cleans(), hold();
  puts("ALL OK");
}
