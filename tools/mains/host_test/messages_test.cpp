// box_messages.h: what the mains box tells the app. Run: see README.md beside this file.
#include <cstdio>
#include <string>

#include "box_messages.h"
using namespace box;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); } } while (0)
static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

/** A strict reader for one flat object of numbers, strings, booleans and nulls. */
static bool reads(const std::string &s) {
  size_t p = 0;
  auto str = [&] {
    if (s[p++] != '"') return false;
    for (; p < s.size() && s[p] != '"'; p++) {
      if (static_cast<unsigned char>(s[p]) < 0x20) return false;
      if (s[p] == '\\' && !strchr("\"\\", s[++p])) return false;
    }
    return p++ < s.size();
  };
  if (s[p++] != '{') return false;
  for (;;) {
    if (!str() || s[p++] != ':') return false;
    if (s[p] == '"') {
      if (!str()) return false;
    } else {
      size_t from = p;
      while (p < s.size() && s[p] != ',' && s[p] != '}') p++;
      const std::string v = s.substr(from, p - from);
      char *end;
      strtod(v.c_str(), &end);
      if (v != "null" && v != "true" && v != "false" && (v.empty() || *end || has(v, "nan") || has(v, "inf"))) return false;
    }
    if (s[p] == '}') return p + 1 == s.size();
    if (s[p++] != ',') return false;
  }
}

static CheckIn check_in() {
  CheckIn c{};
  c.at = 1798500000;
  c.heartbeat_s = 300;
  c.pending = 0;
  c.project = "litterbox";
  c.chip = 0;
  c.slot = 1507328;
  c.fw = "0123abcd";
  c.waste_g = 90;
  c.litter_kg = 2.5f;
  c.litter_full_kg = 4.4f;
  c.visits = 3;
  c.deep_clean_due = 1799000000;
  c.deep_clean_days = 21;
  c.cat_name[0] = "One", c.cat_name[1] = "Two";
  c.cat_kg[0] = 5.4f, c.cat_kg[1] = 7.1f;
  c.scale_kg = 4.123f;
  c.box_g = 1690, c.lid_g = 491;
  c.scale_problem = false;
  c.box_state = "normal";
  c.zero_drift_g = -3.0f;
  c.calibrated_at = 1798000000;
  c.uptime_s = 5000;
  c.reset_reason = "Software Reset";
  c.rssi = -61;
  c.cal_page = false;
  c.missing_mask = 0;
  c.base_unstable = false;
  c.wobble_g = 42.0f;
  c.measured_box_g = 1690.0f;
  c.chip_temp_c = 38.5f;
  c.litter_added_g = 800.0f;
  c.auto_box_weight = false;
  c.auto_full_litter = false;
  return c;
}
static std::string stats(const CheckIn &c) {
  static char buf[MAINS_STATS_LEN];
  mains_stats_json(buf, sizeof(buf), c);
  return buf;
}

static void a_box_on_mains() {
  CheckIn c = check_in();
  std::string s = stats(c);
  CHECK(reads(s));
  for (const char *part : {"\"kind\":\"litterbox\"", "\"power\":\"mains\"", "\"heartbeat_s\":300", "\"at\":1798500000",
                           "\"ota_send\":null", "\"ota_result\":null", "\"ota_reason\":null", "\"waste_g\":90",
                           "\"visits_since_clean\":3", "\"cat2_kg\":7.10", "\"scale_kg\":4.123", "\"scale_problem\":false",
                           "\"box_state\":\"normal\"", "\"zero_drift_g\":-3", "\"calibrated_at\":1798000000", "\"uptime_s\":5000",
                           "\"reset_reason\":\"Software Reset\"", "\"rssi\":-61", "\"cal_page\":false",
                           "\"missing_cells_mask\":0", "\"base_unstable\":false", "\"wobble_g\":42", "\"measured_box_g\":1690",
                           "\"chip_temp_c\":38.5", "\"litter_added_g\":800", "\"auto_box_weight\":false",
                           "\"auto_full_litter\":false", "\"set_id\":null"})
    if (!has(s, part)) fails++, printf("FAIL missing %s in %s\n", part, s.c_str());
  for (const char *part : {"battery_", "\"mode\"", "\"checks\""}) CHECK(!has(s, part));
  c.at = 0;
  CHECK(has(stats(c), "\"at\":null"));
}
static void unknown_is_null() {
  CheckIn c = check_in();
  c.waste_g = c.litter_kg = c.visits = c.scale_kg = NAN;
  c.box_g = c.litter_full_kg = c.lid_g = 0;
  c.cat_kg[0] = 0;
  c.zero_drift_g = c.wobble_g = c.rssi = c.measured_box_g = c.chip_temp_c = c.litter_added_g = NAN;
  c.calibrated_at = 0;
  c.box_state = c.reset_reason = nullptr;
  std::string s = stats(c);
  CHECK(reads(s) && !has(s, "nan"));
  for (const char *k : {"waste_g", "litter_kg", "visits_since_clean", "scale_kg", "box_g", "litter_full_kg", "cat1_kg", "zero_drift_g",
                        "wobble_g", "measured_box_g", "chip_temp_c", "litter_added_g", "rssi", "calibrated_at", "box_state", "reset_reason"})
    CHECK(has(s, ("\"" + std::string(k) + "\":null").c_str()));
  CHECK(has(s, "\"lid_g\":0"));  // no lid, not unknown
}
static void the_longest_fits() {
  const std::string name(40, 'x'), reason(120, '"');
  CheckIn c = check_in();
  c.at = c.heartbeat_s = c.chip = c.slot = c.deep_clean_due = UINT32_MAX;
  c.pending = INT32_MIN;
  c.project = c.cat_name[0] = c.cat_name[1] = name.c_str();
  for (float *v : {&c.waste_g, &c.litter_kg, &c.litter_full_kg, &c.visits, &c.deep_clean_days, &c.cat_kg[0], &c.cat_kg[1], &c.scale_kg,
                   &c.box_g, &c.lid_g}) *v = 1234567.0f;
  c.set_id = c.clean_id = "ffffffff";
  c.set_result = c.clean_result = "changed";
  c.zero_drift_g = -1234567;
  c.calibrated_at = c.uptime_s = UINT32_MAX;
  c.reset_reason = reason.c_str();
  c.rssi = -1234567;
  c.missing_mask = 15;
  c.wobble_g = c.measured_box_g = c.litter_added_g = 1234567;
  c.chip_temp_c = -123.4f;
  c.auto_box_weight = c.auto_full_litter = true;
  std::string s = stats(c);
  CHECK(reads(s) && has(s, "\"wobble_g\":1234567") && has(s, "\"measured_box_g\":1234567") && has(s, "\"chip_temp_c\":-123.4") &&
        has(s, "\"litter_added_g\":1234567") && has(s, "\"auto_box_weight\":true") && has(s, "\"auto_full_litter\":true") &&
        s.size() < MAINS_STATS_LEN - 1);
}
static void a_reason_is_escaped() {
  CheckIn c = check_in();
  c.reset_reason = "a \"b\" \\ c\n";
  std::string s = stats(c);
  CHECK(reads(s) && has(s, "a \\\"b\\\" \\\\ c "));
}
static void live() {
  char b[MAINS_LIVE_LEN];
  mains_live_json(b, sizeof(b), 9.46f, 2.5f, true, "normal", 5460.0f);
  CHECK(std::string(b) == "{\"kg\":9.460,\"litter_kg\":null,\"cat_inside\":true,\"tared_g\":5460,\"box_state\":\"normal\"}");
  mains_live_json(b, sizeof(b), NAN, NAN, false, "lifted");
  CHECK(std::string(b) == "{\"kg\":null,\"litter_kg\":null,\"cat_inside\":false,\"tared_g\":null,\"box_state\":\"lifted\"}");
  mains_live_json(b, sizeof(b), 4.0f, 2.5f, false, "normal", 0.0f);
  CHECK(reads(b) && has(b, "\"litter_kg\":2.500") && has(b, "\"tared_g\":0"));
  // Not known yet: the app refuses a message with a null here.
  mains_live_json(b, sizeof(b), NAN, NAN, false, nullptr);
  CHECK(std::string(b) == "{\"kg\":null,\"litter_kg\":null,\"cat_inside\":false,\"tared_g\":null}");
}
static void page() {
  CheckIn c{};
  PageFacts g{};
  char b[MAINS_PAGE_LEN];
  c.at = 0, c.pending = 0, c.fw = "0123abcd", c.scale_kg = NAN;
  c.zero_drift_g = c.wobble_g = c.rssi = NAN;
  g.name = "Mains Litter Box", g.wobble_max_g = 100;
  mains_page_json(b, sizeof(b), c, g);
  CHECK(std::string(b) ==
        "{\"name\":\"Mains Litter Box\",\"kg\":null,\"calibrated\":false,\"cat\":false,\"box_state\":null,\"lid_off\":false,"
        "\"visit\":false,\"held\":0,\"problem\":false,\"unstable\":false,\"cal_at\":null,\"drift\":null,\"wobble\":null,"
        "\"wobble_max\":100,\"rssi\":null,\"broker\":false,\"pending\":0,\"clock\":false,\"fw\":\"0123abcd\",\"uptime\":0,"
        "\"reset\":null,\"cal\":\"/setup\"}");
  // Everything at its longest still fits.
  const std::string reset(80, 'r');
  c.at = c.calibrated_at = c.uptime_s = UINT32_MAX, c.pending = g.held = 2000000000, c.scale_kg = -12345.678f;
  c.zero_drift_g = c.wobble_g = c.rssi = -1234567.0f, c.box_state = "lifted", c.reset_reason = reset.c_str();
  g.calibrated = g.cat = g.broker = g.wifi = true;
  mains_page_json(b, sizeof(b), c, g);
  CHECK(reads(b) && has(b, reset.c_str()) && has(b, "\"clock\":true") && has(b, "\"rssi\":-1234567,"));
  g.wifi = false;  // the sensor keeps its last reading
  mains_page_json(b, sizeof(b), c, g);
  CHECK(has(b, "\"rssi\":null,"));
}
static void timer() {
  for (uint32_t t0 : {5000u, UINT32_MAX - 6000u}) {  // millis() wraps in the second
    CheckInTimer t;
    CHECK(!t.due(t0, 1));
    t.connected(t0);
    CHECK(t.due(t0, 1) && t.due(t0 + 1000, 1));  // still, until one was sent
    t.sent(t0 + 1000, 1);
    CHECK(!t.due(t0 + 2000, 2) && t.due(t0 + 3000, 2));  // changed, but at most every 2 s
    CHECK(!t.due(t0 + 9999, 1) && t.due(t0 + 10000, 1));
    t.sent(t0 + 10000, 1);
    CHECK(!t.due(t0 + 20000, 1) && !t.due(t0 + 309999, 1) && t.due(t0 + 310000, 1));
    t.sent(t0 + 310000, 1);
    t.connected(t0 + 310500);
    CHECK(t.due(t0 + 310500, 1));
  }
}
static void what_counts_as_a_change() {
  const uint32_t was = fingerprint(check_in());
  CheckIn c = check_in();
  c.at++, c.scale_kg += 1, c.cat_kg[0] += 0.001f, c.uptime_s++, c.rssi--, c.zero_drift_g++, c.wobble_g++, c.chip_temp_c += 1.0f;
  CHECK(fingerprint(c) == was);
  int i = 0;
  auto changes = [&](auto change) {
    CheckIn d = check_in();
    change(d);
    if (fingerprint(d) == was) fails++, printf("FAIL change %d not seen\n", i);
    i++;
  };
  changes([](CheckIn &d) { d.waste_g = 120; });
  changes([](CheckIn &d) { d.waste_g = NAN; });
  changes([](CheckIn &d) { d.litter_kg = 2.4f; });
  changes([](CheckIn &d) { d.litter_full_kg = 4.5f; });
  changes([](CheckIn &d) { d.visits = 4; });
  changes([](CheckIn &d) { d.deep_clean_due++; });
  changes([](CheckIn &d) { d.deep_clean_days = 14; });
  changes([](CheckIn &d) { d.cat_kg[1] = 7.2f; });
  changes([](CheckIn &d) { d.box_g = 1700; });
  changes([](CheckIn &d) { d.lid_g = 0; });
  changes([](CheckIn &d) { d.pending = 1; });
  changes([](CheckIn &d) { d.set_id = "0000000a"; });
  changes([](CheckIn &d) { d.set_result = "applied"; });
  changes([](CheckIn &d) { d.clean_id = "0000000a"; });
  changes([](CheckIn &d) { d.clean_result = "changed"; });
  changes([](CheckIn &d) { d.scale_problem = true; });
  changes([](CheckIn &d) { d.box_state = "off"; });
  changes([](CheckIn &d) { d.base_unstable = true; });
  changes([](CheckIn &d) { d.measured_box_g = 1750; });
  changes([](CheckIn &d) { d.measured_box_g = NAN; });
  changes([](CheckIn &d) { d.litter_added_g = 900; });
  changes([](CheckIn &d) { d.auto_box_weight = true; });
  changes([](CheckIn &d) { d.auto_full_litter = true; });
}

int main(int argc, char **) {
  if (argc > 1) return puts(stats(check_in()).c_str()), 0;  // for the app's own reader
  a_box_on_mains();
  unknown_is_null();
  the_longest_fits();
  a_reason_is_escaped();
  live();
  page();
  timer();
  what_counts_as_a_change();
  if (fails) return printf("%d FAILED\n", fails), 1;
  puts("ALL OK");
}
