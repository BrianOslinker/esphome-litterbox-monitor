// components/setup_page/setup_logic.h: what the page's requests are answered, and what it is told.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <string>

#include "components/setup_page/setup_logic.h"
using namespace esphome::setup_page;

static void page_lid() {
  for (float g : {0.0f, 20.0f, 491.0f, 2000.0f}) assert(esphome::litterbox::good_page_lid_g(g));
  for (float g : {1.0f, 19.9f, -1.0f, 2000.1f, NAN, INFINITY}) assert(!esphome::litterbox::good_page_lid_g(g));
}

static void numbers() {
  float f;
  for (const char *s : {"0", "81000", "-20010.5", "2.05", "1e3", "1.5E-2", ".5", "+4"}) assert(parse_number(s, &f));
  assert(parse_number("-20010.5", &f) && f == -20010.5f);
  for (const char *s : {"", " 1", "1 ", "1,5", "2kg", "nan", "inf", "-inf", "infinity", "0x10", "1e", "e3", ".", "-", "1.2.3", "1e999", "1e39"})
    assert(!parse_number(s, &f));
  assert(!parse_number(std::string("1\0" "2", 3), &f));
  uint32_t n;
  assert(parse_count("0", &n) && n == 0);
  assert(parse_count("4294967295", &n) && n == 4294967295u);
  for (const char *s : {"", "-1", "+1", "1.0", "4294967296", "99999999999999999999", "1x", " 1"}) assert(!parse_count(s, &n));
  bool b;
  assert(parse_flag("1", &b) && b && parse_flag("0", &b) && !b);
  for (const char *s : {"", "2", "true", "01"}) assert(!parse_flag(s, &b));
}

static State held() {
  State s;
  s.boot = 123456, s.gen = 2, s.weights = true, s.held = true;
  s.facts.plate_g = 1690, s.facts.plate_tol_g = 150;
  return s;
}

static void start_measure_finish() {
  State s = held();
  s.held = false;
  assert(check_start(s) == 200 && check_measure(s) == 409);
  s.held = true;
  assert(check_measure(s) == 200);
  bool sure;
  assert(check_finish("0", s, &sure) == 200 && !sure);
  assert(check_finish("1", s, &sure) == 200 && sure);
  assert(check_finish("", s, &sure) == 400 && check_finish("yes", s, &sure) == 400);
  // A start or finish on its way, or its script running: neither is taken twice.
  s.waiting = 1;
  assert(check_start(s) == 409 && check_finish("1", s, &sure) == 409);
  s.waiting = 0, s.facts.finishing = true;
  assert(check_start(s) == 409 && check_finish("1", s, &sure) == 409);
}

static void save() {
  State s = held();
  float zero, per_kg;
  const auto go = [&](const char *z, const char *k, const char *boot = "123456", const char *gen = "2") {
    return check_save(z, k, boot, gen, s, &zero, &per_kg);
  };
  assert(go("80990", "20010") == 200 && zero == 80990.0f && per_kg == 20010.0f);
  assert(go("-5", "-20000") == 200 && per_kg == -20000.0f);
  assert(go("", "20010") == 400 && go("80990", "nan") == 400 && go("80990", "20010", "x") == 400 && go("80990", "20010", "123456", "") == 400);
  assert(go("80990", "999") == 400 && go("80990", "1") == 400);
  assert(go("80990", "20010", "123457") == 409 && go("80990", "20010", "123456", "1") == 409);
  s.held = false;
  assert(go("80990", "20010") == 409);
  s.held = true, s.saving = true;
  assert(go("80990", "20010") == 409);
  s.saving = false, s.facts.finishing = true;
  assert(go("80990", "20010") == 409);
}

static void weights() {
  State s = held();
  float g, kg;
  bool measured;
  int slot;
  assert(check_box("1690", "0", s, &g, &measured) == 200 && g == 1690 && !measured);
  assert(check_box("1690", "1", s, &g, &measured) == 200 && measured);
  assert(check_box("499", "0", s, &g, &measured) == 400 && check_box("5001", "1", s, &g, &measured) == 400);
  assert(check_box("", "0", s, &g, &measured) == 400 && check_box("1690", "", s, &g, &measured) == 400);
  // What stands on the plate isn't what was sent, or nothing steady stands there.
  assert(check_box("1900", "1", s, &g, &measured) == 409);
  assert(check_box("1900", "0", s, &g, &measured) == 200);
  s.facts.plate_g = NAN;
  assert(check_box("1690", "1", s, &g, &measured) == 409);
  s = held(), s.held = false;
  assert(check_box("1690", "0", s, &g, &measured) == 409 && check_box("1690", "1", s, &g, &measured) == 409);
  s = held(), s.facts.finishing = true;
  assert(check_box("1690", "0", s, &g, &measured) == 409);

  s = held(), s.held = false;
  assert(check_lid("0", s, &g) == 200 && check_lid("491", s, &g) == 200 && g == 491);
  assert(check_lid("19", s, &g) == 400 && check_lid("2001", s, &g) == 400 && check_lid("", s, &g) == 400);
  assert(check_cat("0", "5.4", s, &slot, &kg) == 200 && slot == 0 && kg == 5.4f);
  assert(check_cat("4", "0", s, &slot, &kg) == 200 && slot == 4 && kg == 0);
  assert(check_cat("5", "5.4", s, &slot, &kg) == 400 && check_cat("-1", "5.4", s, &slot, &kg) == 400);
  assert(check_cat("1.5", "5.4", s, &slot, &kg) == 400 && check_cat("", "5.4", s, &slot, &kg) == 400);
  assert(check_cat("0", "0.5", s, &slot, &kg) == 400 && check_cat("0", "5400", s, &slot, &kg) == 400);
  assert(check_cat("0", "", s, &slot, &kg) == 400);

  s = held(), s.weights = false;
  assert(check_box("1690", "0", s, &g, &measured) == 404 && check_lid("491", s, &g) == 404);
  assert(check_cat("0", "5.4", s, &slot, &kg) == 404);
}

static void json() {
  State s;
  s.boot = 123456, s.gen = 0, s.up = 86, s.cells = 1, s.held = true, s.weights = true, s.saved = 2;
  s.has_capture = true;
  s.capture = {3, 50, true, {81000.2f}, {4.1f}};
  s.facts.kg = 4.12f;
  s.facts.cal = {80990.0f, 20010.0f};
  s.facts.box_g = 1690, s.facts.lid_g = 491;
  s.facts.cats[0] = {"Cat 1", 5.4f};
  s.facts.cats[1] = {"", 7.0f};  // not named: left out
  s.facts.diff_g = -430;         // only with "changed"
  assert(state_json(s) ==
         "{\"boot\":123456,\"gen\":0,\"up\":86,\"cells\":1,\"held\":true,\"answer\":\"ok\","
         "\"capture\":{\"id\":3,\"n\":50,\"ok\":true,\"mean\":[81000.2031],\"sd\":[4.1]},\"measuring\":false,\"kg\":4.120,"
         "\"saved\":2,\"doubt\":false,\"cal\":{\"zero\":80990,\"per_kg\":20010},\"known\":true,"
         "\"box_g\":1690,\"lid_g\":491,\"cats\":[{\"slot\":0,\"name\":\"Cat 1\",\"kg\":5.4}]}");

  // Nothing known, nothing measured, no weights part.
  State n;
  n.boot = 1, n.cells = 1;
  assert(state_json(n) ==
         "{\"boot\":1,\"gen\":0,\"up\":0,\"cells\":1,\"held\":false,\"answer\":\"ok\",\"capture\":null,\"measuring\":false,"
         "\"kg\":null,\"saved\":0,\"doubt\":false,\"cal\":{\"zero\":0,\"per_kg\":1},\"known\":false}");

  // A failed capture, and values that aren't numbers: null, never nan.
  s.capture = {4, 0, false, {NAN}, {NAN}};
  s.facts.kg = NAN, s.facts.box_g = NAN, s.facts.lid_g = INFINITY;
  std::string j = state_json(s);
  assert(j.find("\"ok\":false,\"mean\":[null],\"sd\":[null]") != std::string::npos);
  assert(j.find("\"box_g\":null,\"lid_g\":null") != std::string::npos);
  assert(j.find("nan") == std::string::npos && j.find("inf") == std::string::npos);

  // The answers, and "wait" while one is on its way.
  const esphome::litterbox::HoldAnswer all[] = {esphome::litterbox::HoldAnswer::OK, esphome::litterbox::HoldAnswer::VISIT_OPEN, esphome::litterbox::HoldAnswer::BOX_AWAY,
                                 esphome::litterbox::HoldAnswer::LID_OFF, esphome::litterbox::HoldAnswer::MOVING, esphome::litterbox::HoldAnswer::CHANGED};
  const char *const names[] = {"ok", "visit", "away", "lid", "moving", "changed"};
  for (int i = 0; i < 6; i++) {
    s.facts.answer = all[i];
    assert(state_json(s).find(std::string("\"answer\":\"") + names[i] + "\"") != std::string::npos);
  }
  assert(state_json(s).find("\"answer\":\"changed\",\"diff_g\":-430,") != std::string::npos);
  for (bool running : {false, true}) {
    s.waiting = running ? 0 : 1, s.facts.finishing = running;
    j = state_json(s);
    assert(j.find("\"answer\":\"wait\"") != std::string::npos && j.find("diff_g") == std::string::npos);
  }
  s.waiting = 0, s.facts.finishing = false, s.measure_waiting = true;
  assert(state_json(s).find("\"measuring\":true") != std::string::npos);

  // Names are text, not JSON.
  s.facts.cats[0] = {"A \"b\"\\\n\x01", 0.0f};
  assert(state_json(s).find("\"name\":\"A \\\"b\\\"\\\\\\u000a\\u0001\",\"kg\":0}") != std::string::npos);

  // What was reported gives the same calibration.
  for (float v : {80990.125f, -20012.3457f, 8388606.5f, 1000.0001f}) {
    s.facts.cal = {v, v};
    j = state_json(s);
    const size_t at = j.find("\"per_kg\":") + 9;
    float back;
    assert(parse_number(j.substr(at, j.find('}', at) - at), &back) && back == v);
  }
}

int main() {
  page_lid(), numbers(), start_measure_finish(), save(), weights(), json();
  puts("ALL OK");
}
