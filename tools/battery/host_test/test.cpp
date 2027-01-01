#include "idf_stub.h"
int64_t g_now_us; float g_weight_counts; int g_sck, g_bit;
float g_seq[8]; int g_seq_n, g_seq_i; bool g_dead;
int g_cause; jmp_buf g_sleep_jmp; uint64_t g_sleep_us;
int g_state; uint32_t g_cdata[4]; int g_late_n;
uint32_t g_cal = 7; uint64_t g_rtc_us, g_rtc_ticks;
#include "battery_power.h"
#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
// scale: 0 kg = 100000 counts, 20000 counts/kg -> 1 g = 20 counts
static const float TARE = 100000, COEF = 20000;
static float g_to_counts(float g) { return TARE + g / 1000.0f * COEF; }
// Run one boot; returns mode (CHECK if it slept)
static battery::Mode run_boot(float weight_g) {
  g_weight_counts = g_to_counts(weight_g);
  g_state = 0; g_bit = 0;
  battery::boot() = battery::Boot{};
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return battery::Mode::CHECK; }
  battery::Mode m = battery::early_check({{1, 3, 7, 8}, 2, 4, 0});
  return m;
}
static void sleep_from_firmware(float warm_g) {
  battery::Settings set{TARE, COEF, 5000, 100, 3600, 0, true, true, {1.1f, 0.9f, 1.0f, 1.0f}};
  battery::before_sleep(set, warm_g);
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return; }
  battery::enter_sleep(5000);
}
// The stats are one flat JSON object of strings, numbers, booleans and nulls. Returns
// key -> raw value text, or an empty map if it isn't exactly that.
static std::map<std::string, std::string> parse_flat_json(const char *p) {
  std::map<std::string, std::string> m, bad;
  auto str = [&](std::string *out) {
    if (*p != '"') return false;
    const char *a = p++;
    while (*p && *p != '"' && *p != '\\') p++;
    if (*p != '"') return false;
    *out = std::string(a, ++p);
    return true;
  };
  if (*p++ != '{') return bad;
  for (;;) {
    std::string k, v;
    if (!str(&k) || *p++ != ':') return bad;
    if (*p == '"') {
      if (!str(&v)) return bad;
    } else if (!strncmp(p, "null", 4)) {
      v = "null", p += 4;
    } else if (!strncmp(p, "true", 4)) {
      v = "true", p += 4;
    } else if (!strncmp(p, "false", 5)) {
      v = "false", p += 5;
    } else {
      char *end;
      strtod(p, &end);
      if (end == p) return bad;
      v = std::string(p, static_cast<const char *>(end)), p = end;
    }
    if (!m.emplace(k.substr(1, k.size() - 2), v).second) return bad;
    if (*p == ',') { p++; continue; }
    return *p == '}' && p[1] == '\0' ? m : bad;
  }
}
static void test_litter() {
  auto near = [](float a, float b) { return fabsf(a - b) < 0.001f; };
  assert(near(battery::litter_by_weight(4.578f, 1690, 33), 2.855f) && battery::litter_by_weight(1.65f, 1690, 0) == 0);
  // Unknown: no box weight, no reading, no waste total, or far less than an empty box.
  for (float kg : {battery::litter_by_weight(4.5f, 0, 0), battery::litter_by_weight(NAN, 1690, 0),
                   battery::litter_by_weight(4.5f, 1690, NAN), battery::litter_by_weight(1.2f, 1690, 0)})
    assert(std::isnan(kg));
  // 2 kg on the lid was taken for litter; drift is left alone, and so is what nobody knows.
  assert(near(battery::corrected_litter(4.83f, 2.86f), 2.86f) && near(battery::corrected_litter(2.5f, 2.86f), 2.86f));
  assert(std::isnan(battery::corrected_litter(2.9f, 2.86f)));
  assert(std::isnan(battery::corrected_litter(NAN, 2.86f)) && std::isnan(battery::corrected_litter(2.9f, NAN)));
  char js[64];
  battery::live_json(js, sizeof js, 4.578f, NAN);
  assert(strcmp(js, "{\"kg\":4.578,\"litter_kg\":null}") == 0);
  battery::live_json(js, sizeof js, -4238.123f, -4238.123f);
  assert(js[strlen(js) - 1] == '}');
  printf("litter ok\n");
}
static void test_stats_json() {
  battery::CheckIn c{};
  c.heartbeat_s = 3600;
  c.pending = 0;
  battery::build_info(c);
  static char js[battery::STATS_LEN];
  battery::stats_json(js, sizeof js, NAN, NAN, NAN, -60, c);
  auto m = parse_flat_json(js);
  assert(!m.empty());
  assert(m.at("kind") == "\"litterbox\"" && m.at("at") == "null" && m.at("heartbeat_s") == "3600");
  assert(m.at("pending") == "0" && m.at("project") == "\"litterbox-2\"" && m.at("chip") == "9");
  assert(m.at("slot") == "2031616" && m.at("fw") == "\"7be20312\"");
  assert(m.at("ota_send") == "null" && m.at("ota_result") == "null" && m.at("ota_reason") == "null");
  // The battery: the gauge's steps are 0.004 % and 0.2 %/h, below zero is draining.
  for (const char *key : {"battery_v", "battery_pct", "battery_rate", "chip_temp_c"}) assert(m.at(key) == "null");
  battery::stats_json(js, sizeof js, 4.0587f, 83.7891f, -0.208f, -60, c);
  m = parse_flat_json(js);
  assert(m.at("battery_v") == "4.059" && m.at("battery_pct") == "83.79" && m.at("battery_rate") == "-0.2");
  // What Pet Assistant shows on the box's card: unknown until there is something to say.
  for (const char *key : {"waste_g", "litter_kg", "litter_full_kg", "visits_since_clean", "deep_clean_due", "deep_clean_days"})
    assert(m.at(key) == "null");
  {
    battery::CheckIn x = c;
    x.waste_g = 146.4f;
    x.litter_kg = 3.276f;
    x.litter_full_kg = 4.4f;
    x.visits = 2;
    x.deep_clean_due = 1798000065u;
    x.deep_clean_days = 30;
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    auto n = parse_flat_json(js);
    assert(n.at("waste_g") == "146" && n.at("litter_kg") == "3.276" && n.at("litter_full_kg") == "4.400");
    assert(n.at("visits_since_clean") == "2");
    assert(n.at("deep_clean_due") == "1798000065" && n.at("deep_clean_days") == "30");
    x.cat_name[0] = "Cat 1", x.cat_kg[0] = 5.447f, x.cat_name[1] = "Cat 2", x.cat_kg[1] = 0;
    x.set_id = "1f2e3d4c", x.set_result = "applied";
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    n = parse_flat_json(js);
    assert(n.at("cat1") == "\"Cat 1\"" && n.at("cat1_kg") == "5.45");
    assert(n.at("cat2") == "\"Cat 2\"" && n.at("cat2_kg") == "null");
    assert(n.at("set_id") == "\"1f2e3d4c\"" && n.at("set_result") == "\"applied\"");
    assert(n.at("clean_id") == "null" && n.at("clean_result") == "null");
    assert(n.at("box_g") == "null" && n.at("lid_g") == "null");
    x.box_g = 1690, x.lid_g = 0, x.scale_kg = 4.578f;
    x.chip_temp_c = 23.44f;
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    n = parse_flat_json(js);
    assert(n.at("box_g") == "1690" && n.at("lid_g") == "0" && n.at("scale_kg") == "4.578");
    assert(n.at("chip_temp_c") == "23.4");
    // Weights that only change by themselves with their switch on.
    assert(n.at("measured_box_g") == "null" && n.at("auto_box_weight") == "false" && n.at("auto_full_litter") == "false");
    x.measured_box_g = 1739.6f, x.auto_box_weight = true;
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    n = parse_flat_json(js);
    assert(n.at("measured_box_g") == "1740" && n.at("auto_box_weight") == "true" && n.at("auto_full_litter") == "false");
    // A full weight nobody has set is 0, which is not a box that holds nothing.
    x.litter_full_kg = 0;
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    assert(parse_flat_json(js).at("litter_full_kg") == "null");
  }
  // Integers print exactly, whatever their size: a float holds Unix time only
  // to the nearest 128 s.
  for (uint32_t at : {1798000001u, 1798000065u}) {
    battery::CheckIn x = c;
    x.at = at;
    x.heartbeat_s = x.chip = x.slot = 16777217u;  // the first integer a float can't hold
    x.pending = 16777217;
    battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, x);
    auto n = parse_flat_json(js);
    assert(n.at("at") == std::to_string(at));
    assert(n.at("heartbeat_s") == "16777217" && n.at("pending") == "16777217");
    assert(n.at("chip") == "16777217" && n.at("slot") == "16777217");
  }

  // Every field at its longest.
  battery::State saved = battery::state();
  battery::Boot saved_boot = battery::boot();
  battery::State &s = battery::state();
  s.base_g = s.warm_g = s.cold_off_g = -FLT_MAX;
  s.st.checks = s.st.visit_wakes = s.st.false_wakes = s.st.timeouts = s.st.late_reads = UINT32_MAX;
  s.st.heartbeats = s.st.full_wakes = s.st.max_awake_us = s.st.min_awake_us = UINT32_MAX;
  s.st.slept = 1;
  s.st.sum_awake_us = s.st.sum_wake_us = s.st.sum_ready_us = s.st.full_awake_ms = UINT64_MAX;
  s.missing_mask = 255;
  s.set.interval_ms = UINT32_MAX;
  s.set.wake_g = -FLT_MAX;
  battery::boot().mode = battery::Mode::WARMUP_TRACE;
  battery::boot().cause = INT32_MIN;
  battery::boot().wake_us = UINT32_MAX;
  battery::boot().wake_reading_g = -FLT_MAX;
  c.at = c.heartbeat_s = c.chip = c.slot = UINT32_MAX;
  c.pending = INT32_MIN;
  c.waste_g = c.litter_kg = c.visits = c.deep_clean_days = -FLT_MAX;
  c.litter_full_kg = FLT_MAX;
  c.deep_clean_due = UINT32_MAX;
  c.project = "0123456789012345678901234567890";  // the 31 characters an image header holds
  c.fw = "ffffffff";
  c.ota_send = "ffffffff";
  c.ota_result = "went_back";
  c.ota_reason = "download";
  c.cat_name[0] = c.cat_name[1] = "0123456789012345678901234567890";
  c.cat_kg[0] = c.cat_kg[1] = FLT_MAX;
  c.box_g = c.lid_g = FLT_MAX;
  c.scale_kg = -FLT_MAX;
  c.set_id = c.clean_id = "ffffffff";
  c.set_result = c.clean_result = "applied";
  c.chip_temp_c = c.measured_box_g = -FLT_MAX;
  battery::stats_json(js, sizeof js, -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX, c);
  m = parse_flat_json(js);
  assert(!m.empty());
  assert(m.at("ota_reason") == "\"download\"" && m.at("project").size() == 33);
  assert(m.count("rssi") && m.count("battery_pct") && m.count("chip_temp_c") && m.size() == 59);
  assert(strlen(js) < sizeof js - 1);
  printf("longest stats: %zu of %zu bytes, %zu fields\n", strlen(js), sizeof js, m.size());
  // A buffer too small cuts fields, but never writes past its end.
  char small[64 + 16];
  memset(small, 0x5A, sizeof small);
  battery::stats_json(small, 64, -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX, c);
  for (int i = 64; i < 80; i++) assert(small[i] == 0x5A);
  assert(strlen(small) < 64);
  battery::state() = saved;
  battery::boot() = saved_boot;
}

// The echo core: a token out, the same token back on the same connection in time.
static void test_echo() {
  using R = battery::Echo::Result;
  battery::MqttLink link;
  battery::Echo e;
  char tok[battery::Echo::TOKEN_LEN + 1], old[battery::Echo::TOKEN_LEN + 1];
  assert(link.id() == 0);
  link.down();
  assert(link.id() == 0);
  link.up();
  uint32_t conn = link.id();
  assert(conn != 0);
  // the right token within the time
  e.begin(conn, 0xab12, 1000, 15000, tok);
  assert(strlen(tok) == 8);
  assert(e.poll(link.id(), 1000) == R::WAITING);
  e.heard(tok, 8);
  assert(e.poll(link.id(), 1020) == R::HEARD);
  // a new token forgets the last one; wrong, short and longer texts don't count
  memcpy(old, tok, sizeof tok);
  e.begin(conn, 0xcd34, 2000, 15000, tok);
  assert(strcmp(old, tok) != 0);
  e.heard(old, 8);
  e.heard(tok, 7);
  e.heard("", 0);
  std::string longer = std::string(tok) + "0";
  e.heard(longer.data(), longer.size());
  assert(e.poll(link.id(), 2000 + 14999) == R::WAITING);
  // none in 15 s
  assert(e.poll(link.id(), 2000 + 15000) == R::FAILED);
  // across the millisecond counter's wrap
  e.begin(conn, 5, 0xFFFFFF00u, 15000, tok);
  assert(e.poll(link.id(), 100) == R::WAITING);
  // the connection dropped, or was replaced, since what is being confirmed was sent:
  // an echo then proves nothing
  e.begin(conn, 0xef56, 3000, 15000, tok);
  link.down();
  e.heard(tok, 8);
  assert(e.poll(link.id(), 3010) == R::FAILED);
  link.up();
  assert(link.id() != conn);
  assert(e.poll(link.id(), 3020) == R::FAILED);
  uint32_t second = link.id();
  link.up();  // reconnected without a disconnect seen
  assert(link.id() != second && link.id() != 0);
  // Two waiters at once: the visit store's, and the firmware's for its self-test
  // or the app's notice (one object, never both). Each hears both tokens, in
  // either order, before it gets to look.
  const uint32_t now = link.id();
  for (bool store_first : {true, false}) {
    battery::Echo store, firmware;
    char a[battery::Echo::TOKEN_LEN + 1], b[battery::Echo::TOKEN_LEN + 1];
    store.begin(now, 0x1111, 5000, 15000, a);
    firmware.begin(now, 0x2222, 5001, 2000, b);
    for (const char *t : {store_first ? a : b, store_first ? b : a}) {
      store.heard(t, 8);
      firmware.heard(t, 8);
    }
    assert(store.poll(now, 5010) == R::HEARD && firmware.poll(now, 5010) == R::HEARD);
    // Heard once is not heard for the next token, nor does the last one count again.
    store.begin(now, 0x3333, 6000, 15000, tok);
    assert(store.poll(now, 6000) == R::WAITING);
    store.heard(a, 8);
    assert(store.poll(now, 6010) == R::WAITING);
    store.heard(tok, 8);
    store.heard(b, 8);
    assert(store.poll(now, 6020) == R::HEARD);
  }
  // no connection at all
  e.begin(0, 1, 0, 15000, tok);
  e.heard(tok, 8);
  assert(e.poll(0, 0) == R::FAILED);
  printf("echo core ok\n");
}
// broker_confirms(): the wait around the core, with a fake broker.
static void test_broker_confirms() {
  battery::MqttLink &link = battery::mqtt_link();
  std::string sent;
  int sends = 0;
  // no sender yet, then no connection: false at once, nothing sent
  assert(!battery::broker_confirms(15000));
  battery::echo_sender() = [&](const char *t) { sends++; sent = t; battery::echo().heard(t, strlen(t)); return true; };
  link.down();
  assert(!battery::broker_confirms(15000) && sends == 0);
  link.up();
  int64_t t0 = g_now_us;
  assert(battery::broker_confirms(15000) && sends == 1 && g_now_us - t0 < 100000);
  // a wrong token, or none: false after 15 s
  battery::echo_sender() = [&](const char *) { battery::echo().heard("00000000", 8); return true; };
  t0 = g_now_us;
  assert(!battery::broker_confirms(15000));
  assert(g_now_us - t0 >= 15000000 && g_now_us - t0 < 15100000);
  // the token can't be sent: false at once
  battery::echo_sender() = [](const char *) { return false; };
  t0 = g_now_us;
  assert(!battery::broker_confirms(15000) && g_now_us == t0);
  // reconnected between the visit's publish and the echo
  battery::echo_sender() = [&](const char *t) { battery::echo().heard(t, strlen(t)); return true; };
  uint32_t before = link.id();
  link.down();
  link.up();
  assert(!battery::broker_confirms(15000, before));
  assert(battery::broker_confirms(15000, link.id()));
  battery::echo_sender() = nullptr;
  link.down();
  printf("broker_confirms ok\n");
}

// How long a wake waits for the network: from boot, or from the last visit.
static void test_ship_grace() {
  const uint32_t G = 60000;
  // The interval calls it once a second.
  auto run = [&](battery::ShipGrace &g, uint32_t from, uint32_t to, bool open, int pending) {
    bool over = false;
    for (uint32_t t = from; t != to; t += 1000) over = g.over(t, open, pending, G);
    return over;
  };
  // no broker, no visit: the grace from boot
  battery::ShipGrace idle;
  assert(!idle.over(59999, false, 0, G) && idle.over(60000, false, 0, G));
  // a long visit: the grace starts when its event closes, not at boot
  battery::ShipGrace lng;
  assert(!run(lng, 1000, 201000, true, 0));       // open for 200 s
  assert(!lng.over(201000, false, 1, G));         // closed and journaled
  assert(!run(lng, 202000, 261000, false, 1));    // 15 s wait + 30 s retry fit
  assert(lng.over(261000, false, 1, G));          // no broker: ends after the grace
  // several visits: each one starts it again; delivering one does not
  battery::ShipGrace many;
  run(many, 1000, 100000, true, 0);
  assert(!many.over(100000, false, 1, G));
  assert(!many.over(130000, false, 2, G));        // journaled between two ticks
  assert(!many.over(150000, false, 1, G));        // one delivered
  assert(!many.over(189999, false, 1, G) && many.over(190000, false, 1, G));
  // an event that closed without an entry counts too
  battery::ShipGrace lost;
  run(lost, 1000, 101000, true, 0);
  assert(!lost.over(101000, false, 0, G) && lost.over(160000, false, 0, G));
  // millis() wraps during the grace
  battery::ShipGrace wrap;
  const uint32_t close = 0xFFFFFFFFu - 10000;
  assert(!wrap.over(close, true, 0, G));
  assert(!wrap.over(close + 1000, false, 1, G));
  assert(!wrap.over(close + 60999, false, 1, G) && wrap.over(close + 61000, false, 1, G));
  printf("ship grace ok\n");
}

// Undoing a bad update: the self-test's verdict, and the flash record both
// images read and write.
static void test_self_test() {
  using battery::judge;
  using battery::Reason;
  using battery::Verdict;
  const uint32_t LIMIT = 180000;
  // Everything works at once, but it also has to keep running for a while.
  assert(judge({true, true, true}, 0) == Verdict::WAIT && judge({true, true, true}, 59999) == Verdict::WAIT);
  assert(judge({true, true, true}, 60000) == Verdict::ACCEPT);
  assert(judge({true, true, true}, LIMIT + 5000) == Verdict::ACCEPT);
  for (int bits = 0; bits < 7; bits++) {
    battery::SelfTest t{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
    assert(judge(t, 0) == Verdict::WAIT && judge(t, LIMIT - 1) == Verdict::WAIT);
    assert(judge(t, LIMIT) == Verdict::GO_BACK && judge(t, UINT32_MAX) == Verdict::GO_BACK);
  }
  // the first missing one is the reason
  assert(battery::first_missing({false, false, false}) == Reason::WIFI);
  assert(battery::first_missing({true, false, false}) == Reason::BROKER);
  assert(battery::first_missing({true, true, false}) == Reason::SCALE);
  assert(battery::first_missing({true, true, true}) == Reason::NONE);

  // Scale: four plausible cells, and a total within -20 to 40 kg once calibrated.
  const float tare = 100000, coef = 20000;  // counts at 0 kg, counts per kg
  const int32_t ok[4] = {60000, 70000, 80000, 90000};
  assert(battery::scale_plausible(ok, 300000, tare, coef, true));  // 10 kg
  assert(battery::scale_plausible(ok, tare + 40 * coef, tare, coef, true) && !battery::scale_plausible(ok, tare + 41 * coef, tare, coef, true));
  assert(battery::scale_plausible(ok, tare - 20 * coef, tare, coef, true) && !battery::scale_plausible(ok, tare - 21 * coef, tare, coef, true));
  assert(!battery::scale_plausible(ok, NAN, tare, coef, true));
  assert(battery::scale_plausible(ok, tare - 10 * coef, tare, -coef, true));  // a scale wired the other way round
  assert(battery::scale_plausible(ok, 300000, tare, coef, false));  // calibrated during the trial
  // Never calibrated: the total means nothing yet, only the cells count. But a
  // box that was calibrated has lost it, and would stay awake until it is flat.
  for (float none : {1.0f, 0.0f, NAN}) {
    assert(!battery::calibrated(none));
    assert(battery::scale_plausible(ok, 9e6f, tare, none, false) && !battery::scale_plausible(ok, 9e6f, tare, none, true));
  }
  assert(battery::calibrated(coef) && battery::calibrated(-coef));
  // A cell at either end of the HX711's range is broken or not connected.
  for (int c = 0; c < 4; c++)
    for (int32_t rail : {0x7FFFFF, -0x800000}) {
      int32_t bad[4] = {60000, 70000, 80000, 90000};
      bad[c] = rail;
      assert(!battery::scale_plausible(bad, 300000, tare, coef, true) && !battery::scale_plausible(bad, 300000, tare, 1.0f, false));
    }
  printf("self-test ok\n");
}

// An accepted image that keeps crashing goes back too, until it has slept and
// been heard from again.
static void test_probation() {
  using namespace battery;
  const char *OLD = "0a0a0a0a", *NEW = "7be20312", *SEND = "9f2c41aa";
  OtaRecord blank{};
  auto start = [](OtaRecord &r, const char *build, bool crashed, Image image = Image::SETTLED) {
    return on_start(r, build, image, false, true, crashed);
  };
  OtaRecord r = installing(blank, SEND, NEW);
  assert(r.probation == 0 && start(r, NEW, false, Image::TRIAL) == Start::TRIAL);
  r = accepted(r, Reason::NONE);
  const OtaRecord fresh = r;
  assert(r.probation == PROBATION_CRASHES);
  // Other resets (power, the button, a restart on purpose) don't count.
  for (int i = 0; i < 10; i++) assert(start(r, NEW, false) == Start::NORMAL && r == fresh);
  // The third crash is one too many.
  assert(start(r, NEW, true) == Start::NORMAL && start(r, NEW, false) == Start::NORMAL);
  assert(start(r, NEW, true) == Start::NORMAL && r.state == OtaState::INSTALLED);
  assert(start(r, NEW, true) == Start::GO_BACK && r.reason == Reason::CRASH);
  const OtaRecord going = r;
  // The power goes before the boot slot is changed: it still goes back.
  assert(start(r, NEW, false) == Start::GO_BACK && r == going);
  // The old image reports it, and doesn't collect that send again.
  assert(start(r, OLD, false) == Start::NORMAL && r.state == OtaState::WENT_BACK && r.reason == Reason::CRASH);
  assert(!strcmp(r.over_send, SEND) && r.over_state == OtaState::WENT_BACK);
  // ... and its own crashes are not the new one's.
  const OtaRecord back = r;
  for (int i = 0; i < 5; i++) assert(start(r, OLD, true) == Start::NORMAL && r == back);
  // Nothing to go back to: it stays, and isn't sent back again.
  r = accepted(going, Reason::CRASH);
  const OtaRecord stays = r;
  for (int i = 0; i < 5; i++) assert(start(r, NEW, true) == Start::NORMAL && r == stays);
  // Proven: crashes are only crashes.
  r = proven(fresh);
  const OtaRecord ok = r;
  assert(ok.probation == 0 && ok.state == OtaState::INSTALLED);
  for (int i = 0; i < 5; i++) assert(start(r, NEW, true) == Start::NORMAL && r == ok);
  // One uploaded by hand is on probation as well.
  r = blank;
  assert(start(r, NEW, false, Image::TRIAL) == Start::TRIAL);
  r = accepted(r, Reason::NONE);
  start(r, NEW, true), start(r, NEW, true);
  assert(start(r, NEW, true) == Start::GO_BACK);
  // Flash written by an image from before probation: not on probation.
  uint8_t raw[RECORD_MAX_SIZE];
  memcpy(raw, &fresh, sizeof fresh);
  assert(read_record(raw, offsetof(OtaRecord, probation)).probation == 0);
  printf("probation ok\n");
}

static void test_ota_record() {
  using namespace battery;
  const char *OLD = "0a0a0a0a", *NEW = "7be20312", *SEND = "9f2c41aa";
  auto is = [](const OtaRecord &r, const char *send, const char *result, const char *reason) {
    auto same = [](const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); };
    return same(r.send_or_null(), send) && same(result_str(r.state), result) && same(reason_str(r.reason), reason);
  };
  OtaRecord blank{};
  assert(is(blank, nullptr, nullptr, nullptr));
  // Nothing going on: an ordinary start changes nothing (so nothing is written).
  OtaRecord r = blank;
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && r == blank);

  // Installed: noted before the reboot, on trial after it, accepted.
  r = installing(blank, SEND, NEW);
  assert(is(r, SEND, nullptr, nullptr) && !strcmp(r.build, NEW));
  OtaRecord before = r;
  assert(on_start(r, NEW, Image::TRIAL, false) == Start::TRIAL);
  assert(r.state == OtaState::TRIAL && is(r, SEND, nullptr, nullptr));
  OtaRecord trial = r;
  r = accepted(trial, Reason::NONE);
  assert(is(r, SEND, "installed", nullptr) && !strcmp(r.over_send, SEND) && r.over_state == OtaState::INSTALLED);
  OtaRecord done = r;
  assert(on_start(r, NEW, Image::SETTLED, false) == Start::NORMAL && r == done);
  // Accepted, but the power went before that was noted: still installed.
  r = trial;
  assert(on_start(r, NEW, Image::SETTLED, false) == Start::NORMAL && r == done);

  // The new image failed its test and said why: the old one reports it, once.
  r = trial;
  r.reason = Reason::BROKER;
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && is(r, SEND, "went_back", "broker"));
  assert(!strcmp(r.over_send, SEND));
  OtaRecord back = r;
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && r == back);
  // It crashed or hung on trial, or before it could even note that.
  for (const OtaRecord &died : {trial, before}) {
    r = died;
    assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && r == [&] {
      OtaRecord x = back;
      x.reason = x.over_reason = Reason::CRASH;
      return x;
    }());
  }
  // The same build installed over itself failed its test: still "went back".
  r = trial;
  r.reason = Reason::WIFI;
  assert(on_start(r, NEW, Image::SETTLED, false) == Start::NORMAL && is(r, SEND, "went_back", "wifi"));

  // Installed by hand (USB, esphome upload): no send, and the last failed send
  // is remembered.
  r = back;
  assert(on_start(r, NEW, Image::TRIAL, false) == Start::TRIAL);
  assert(is(r, nullptr, nullptr, nullptr) && !strcmp(r.build, NEW) && !strcmp(r.over_send, SEND));
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && is(r, nullptr, "went_back", "crash"));
  assert(!strcmp(r.over_send, SEND));
  // ... also when another build was about to be installed.
  r = before;
  assert(on_start(r, "11111111", Image::TRIAL, false) == Start::TRIAL && is(r, nullptr, nullptr, nullptr));
  // Flashed over USB after an update: "installed" was about another build.
  r = done;
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && is(r, nullptr, nullptr, nullptr));

  // ... or another build uploaded by hand while the app's was still on trial.
  r = trial;
  r.reason = Reason::SCALE;
  assert(on_start(r, "11111111", Image::TRIAL, false) == Start::TRIAL && is(r, nullptr, nullptr, nullptr));
  assert(!strcmp(r.over_send, SEND) && r.over_state == OtaState::INSTALLED && r.over_reason == Reason::SCALE);
  // The power went after the download, before the boot slot was switched: the
  // new build never ran, so that is a failed try and not "went back".
  r = before;
  r.tries = 1;
  assert(on_start(r, OLD, Image::SETTLED, false, false) == Start::NORMAL && is(r, SEND, "not_yet", "download"));
  assert(r.tries == 1 && r.over_send[0] == '\0');
  r = before;
  r.tries = 3;
  assert(on_start(r, OLD, Image::SETTLED, false, false) == Start::NORMAL && is(r, SEND, "failed", "download"));
  assert(!strcmp(r.over_send, SEND) && r.over_state == OtaState::FAILED);

  // A second start on trial: the bootloader should have gone back by itself, so
  // it is one that can't. Do it from here.
  r = trial;
  assert(on_start(r, NEW, Image::TRIAL, false) == Start::GO_BACK && r.reason == Reason::CRASH);
  // Waking from deep sleep on trial (never meant to happen) is no crash.
  r = trial;
  assert(on_start(r, NEW, Image::TRIAL, true) == Start::TRIAL && r == trial);

  // Nothing to go back to: the new build stays, with what failed.
  r = accepted(trial, Reason::SCALE);
  assert(is(r, SEND, "installed", "scale"));

  // It crashed on trial, but nothing in the other slot boots, so the bootloader
  // started it again: it stays, and not as a clean install.
  for (const OtaRecord &died : {trial, before}) {
    r = died;
    assert(on_start(r, NEW, Image::ABORTED, false) == Start::NORMAL && is(r, SEND, "installed", "crash"));
    OtaRecord kept = r;
    assert(on_start(r, NEW, Image::ABORTED, false) == Start::NORMAL && r == kept);
  }
  // ... or it had failed its test and was going back.
  r = trial;
  r.reason = Reason::BROKER;
  assert(on_start(r, NEW, Image::ABORTED, false) == Start::NORMAL && is(r, SEND, "installed", "broker"));

  // "This box was calibrated" outlives every update, by the app or by hand.
  assert(!blank.was_calibrated());
  OtaRecord cal = blank;
  cal.set_calibrated(true);
  assert(cal.was_calibrated() && cal != blank);
  r = installing(cal, SEND, NEW);
  assert(on_start(r, NEW, Image::TRIAL, false) == Start::TRIAL && r.was_calibrated());
  assert(accepted(r, Reason::NONE).was_calibrated());
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && r.was_calibrated());
  r = cal;  // no record of an update yet, and one uploaded by hand
  assert(on_start(r, NEW, Image::TRIAL, false) == Start::TRIAL && r.was_calibrated());
  r = accepted(r, Reason::NONE);  // then flashed over USB
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && r.was_calibrated());
  // Clearing it leaves other bits alone: a later image may use them.
  r.flags = 0xFF;
  r.set_calibrated(false);
  assert(!r.was_calibrated() && r.flags == 0xFE);

  // Flash: what one image writes, the other reads.
  uint8_t raw[RECORD_MAX_SIZE];
  memset(raw, 0xEE, sizeof raw);
  memcpy(raw, &back, sizeof back);
  assert(read_record(raw, sizeof back) == back);
  assert(read_record(raw, RECORD_V1_SIZE - 1) == blank && read_record(raw, 0) == blank);
  // A state or reason this image doesn't know: the rest still counts, above all
  // the send that must not be installed again.
  raw[offsetof(OtaRecord, reason)] = 200;
  assert(read_record(raw, sizeof back).reason == Reason::NONE);
  raw[offsetof(OtaRecord, state)] = 200;
  r = read_record(raw, sizeof back);
  assert(is(r, SEND, nullptr, nullptr) && !strcmp(r.over_send, SEND));
  memset(raw, 0xFF, sizeof raw);
  assert(read_record(raw, sizeof raw) == blank);
  memset(raw, 0, sizeof raw);
  assert(read_record(raw, sizeof raw) == blank);
  memcpy(raw, &back, sizeof back);
  memset(raw + offsetof(OtaRecord, send), 'x', sizeof back.send);  // no terminator
  assert(strlen(read_record(raw, sizeof back).send) == sizeof(back.send) - 1);

  // A later image's record has more fields at the end.
  struct Later : OtaRecord {
    char extra[5] = {'n', 'o', 'n', 'e', 0};
  };
  static_assert(sizeof(Later) == sizeof(OtaRecord) + 5, "extra follows directly");
  // It reads this image's shorter record: nothing lost, its own field at its default.
  RecordBlob blob;
  assert(blob.put(before) && blob.len == sizeof(OtaRecord));
  Later later = read_record<Later>(blob.data, blob.len);
  assert(static_cast<OtaRecord &>(later) == before && !strcmp(later.extra, "none"));
  // It writes its own; this image reads that, and updates its part of it only.
  later.reason = Reason::WIFI;
  later.state = OtaState::TRIAL;
  memcpy(later.extra, "kept", 5);
  RecordBlob theirs;
  memcpy(theirs.data, &later, sizeof later);
  theirs.len = sizeof later;
  r = theirs.get();
  assert(on_start(r, OLD, Image::SETTLED, false) == Start::NORMAL && is(r, SEND, "went_back", "wifi"));
  assert(theirs.put(r) && theirs.len == sizeof later && theirs.get() == r);
  later = read_record<Later>(theirs.data, theirs.len);
  assert(is(later, SEND, "went_back", "wifi") && !strcmp(later.over_send, SEND) && !strcmp(later.extra, "kept"));
  // Unchanged: nothing to write.
  assert(!theirs.put(r) && !RecordBlob{}.put(blank));
  // Bytes that are no record don't linger behind a new one.
  memset(theirs.data, 0xFF, sizeof theirs.data);
  theirs.len = sizeof theirs.data;
  assert(theirs.put(back) && theirs.len == sizeof back && theirs.get() == back);

  // An id that is too long is cut, never overrun.
  assert(strlen(installing(blank, "0123456789abcdef", NEW).send) == sizeof(blank.send) - 1);
  printf("ota record ok\n");
}

// Awake for long: a check-in every interval, counted from the last one.
static void test_check_in_due() {
  using battery::check_in_due;
  assert(!check_in_due(1000 + 3599999, 1000, 3600) && check_in_due(1000 + 3600000, 1000, 3600));
  assert(!check_in_due(43199999, 0, 43200) && check_in_due(43200000, 0, 43200));  // the longest setting
  // millis() starts again at 0 after 49.7 days.
  const uint32_t before = UINT32_MAX - 999;  // 1 s to go
  assert(!check_in_due(298999, before, 300) && check_in_due(299000, before, 300));
  assert(!check_in_due(before, before, 300));
  printf("check-in while awake ok\n");
}

// Collecting an update from the app.
static void test_notice() {
  using namespace battery;
  static const char *const CODE = "00112233445566778899aabbccddeeff", *const MD5 = "FFeeddccbbaa99887766554433221100";
  Notice n = make_notice("9f2c41aa", "7BE20312", 1102544, MD5, CODE);
  assert(n.valid() && !strcmp(n.send, "9f2c41aa") && !strcmp(n.fw, "7be20312") && n.size == 1102544);
  assert(!strcmp(n.md5, "ffeeddccbbaa99887766554433221100") && !strcmp(n.code, CODE));
  assert(!Notice{}.valid());
  assert(!make_notice(nullptr, nullptr, 0, nullptr, nullptr).valid());
  for (const char *bad : {"", "9f2c41a", "9f2c41aab", "9f2c41ag", "9f2c\"1aa"}) {
    assert(!make_notice(bad, "7be20312", 1, MD5, CODE).valid());
    assert(!make_notice("9f2c41aa", bad, 1, MD5, CODE).valid());
  }
  for (const char *bad : {"", "../../../../etc/passwd/aaaaaaaaaa", "00112233445566778899aabbccddeef",
                          "00112233445566778899aabbccddeeff0", "00112233445566778899aabbccddeef?"}) {
    assert(!make_notice("9f2c41aa", "7be20312", 1, bad, CODE).valid());
    assert(!make_notice("9f2c41aa", "7be20312", 1, MD5, bad).valid());
  }
  assert(!make_notice("9f2c41aa", "7be20312", 0, MD5, CODE).valid());
  printf("notice ok\n");
}

static void test_decide() {
  using namespace battery;
  static const char *const OLD = "a41c9e00", *const NEW = "7be20312", *const SEND = "9f2c41aa", *const AGAIN = "0badcafe";
  static const char *const HEX32 = "00112233445566778899aabbccddeeff";
  static const uint32_t SLOT = 2031616;
  const Notice n = make_notice(SEND, NEW, 1102544, HEX32, HEX32);
  const Notice again = make_notice(AGAIN, NEW, 1102544, HEX32, HEX32);
  BoxState ok{};
  ok.near_empty = true;
  ok.battery_pct = 25.1f;
  ok.battery_v = 3.61f;
  OtaRecord blank{};
  auto look = [&](const Notice &notice, const BoxState &box, const OtaRecord &r, const char *running = nullptr,
                  Reason this_wake = Reason::NONE) {
    return decide(notice, box, History{r, running ? running : OLD, SLOT, this_wake});
  };
  const Decision install{Action::INSTALL, OtaState::NONE, Reason::NONE};
  auto not_yet = [](Reason why) { return Decision{Action::NOT_YET, OtaState::NOT_YET, why}; };
  auto ignore = [](OtaState s, Reason why) { return Decision{Action::IGNORE, s, why}; };
  assert(look(n, ok, blank) == install);

  // Malformed, empty, or too big for the slot.
  assert(look(Notice{}, ok, blank) == ignore(OtaState::NONE, Reason::NONE));
  Notice big = n;
  big.size = SLOT;
  assert(look(big, ok, blank) == install);
  big.size++;
  assert(look(big, ok, blank) == ignore(OtaState::NONE, Reason::NONE));

  // Busy. Each on its own, and before the battery.
  for (int i = 0; i < 4; i++) {
    BoxState b = ok;
    b.battery_pct = NAN;
    if (i == 0) b.visit_open = true;
    if (i == 1) b.visits_waiting = 1;
    if (i == 2) b.near_empty = false;
    if (i == 3) b.updating = true;
    assert(look(n, b, blank) == not_yet(Reason::BUSY));
  }
  // On probation: trying another would forget the count of its crashes.
  const OtaRecord fresh = accepted(installing(blank, SEND, OLD), Reason::NONE);
  assert(look(again, ok, fresh) == not_yet(Reason::BUSY));
  assert(look(again, ok, proven(fresh)) == install);
  // Battery: above 25 % and above 3.6 V, with a working gauge.
  for (auto [pct, v] : {std::pair{25.0f, 3.9f}, {80.0f, 3.60f}, {NAN, 3.9f}, {80.0f, NAN}, {NAN, NAN}, {0.0f, 0.0f}}) {
    BoxState b = ok;
    b.battery_pct = pct;
    b.battery_v = v;
    assert(look(n, b, blank) == not_yet(Reason::BATTERY));
  }

  // Already running it, whatever else is going on.
  BoxState busy{};
  assert(look(n, busy, blank, NEW) == ignore(OtaState::INSTALLED, Reason::NONE));
  // ... with the reason, if it only stayed because there was nothing to go back to.
  OtaRecord stayed = accepted(installing(blank, SEND, NEW), Reason::SCALE);
  assert(look(n, ok, stayed, NEW) == ignore(OtaState::INSTALLED, Reason::SCALE));
  // ... but on trial that isn't settled yet: no result.
  BoxState trial = ok;
  trial.on_trial = true;
  assert(look(n, trial, installing(blank, SEND, NEW), NEW) == ignore(OtaState::NONE, Reason::NONE));
  assert(look(again, trial, blank) == not_yet(Reason::BUSY));

  // It went back: never again under this send, also after a power cut (the
  // record is what flash holds). Under a new send, yes.
  OtaRecord r = installing(blank, SEND, NEW);
  r.state = OtaState::TRIAL;
  r.reason = Reason::BROKER;
  on_start(r, OLD, Image::SETTLED, false);
  RecordBlob flash;
  flash.put(r);
  assert(look(n, ok, flash.get()) == ignore(OtaState::WENT_BACK, Reason::BROKER));
  assert(look(again, ok, flash.get()) == install);
  // Still so after another build was uploaded by hand, and after USB.
  on_start(r, "11111111", Image::TRIAL, false);
  assert(look(n, ok, r, "11111111") == ignore(OtaState::WENT_BACK, Reason::BROKER));
  // Installed, then replaced by hand: the old notice doesn't undo that.
  OtaRecord done = accepted(installing(blank, SEND, NEW), Reason::NONE);
  on_start(done, OLD, Image::SETTLED, false);
  assert(look(n, ok, done) == ignore(OtaState::INSTALLED, Reason::NONE));

  // Three tries. The record is written before each as if it had failed already,
  // so a crash or power cut during the download needs nothing more.
  r = blank;
  r.set_calibrated(true);
  for (int i = 1; i <= 3; i++) {
    assert(look(n, ok, r) == install);
    r = try_started(r, n);
    assert(r.tries == i && !strcmp(r.send, SEND) && !strcmp(r.build, NEW) && r.was_calibrated());
    if (i < 3) {
      assert(r.state == OtaState::NOT_YET && r.reason == Reason::DOWNLOAD);
      // One a wake; what is in the way now comes first.
      assert(look(n, ok, r, OLD, Reason::DOWNLOAD) == not_yet(Reason::DOWNLOAD));
      assert(look(n, busy, r, OLD, Reason::DOWNLOAD) == not_yet(Reason::BUSY));
      OtaRecord cut = r;
      assert(on_start(cut, OLD, Image::SETTLED, false) == Start::NORMAL && cut == r);
    }
    r = try_failed(r, i == 3 ? Reason::CHECKSUM : Reason::DOWNLOAD);
  }
  assert(r.state == OtaState::FAILED && look(n, ok, r) == ignore(OtaState::FAILED, Reason::CHECKSUM));
  assert(look(n, busy, r) == ignore(OtaState::FAILED, Reason::CHECKSUM));
  OtaRecord later = r;
  assert(on_start(later, OLD, Image::SETTLED, false) == Start::NORMAL && later == r);
  // A new send starts counting again, and the third try can still succeed.
  assert(look(again, ok, r) == install && try_started(r, again).tries == 1);
  OtaRecord third = try_started(try_started(try_started(blank, n), n), n);
  assert(third.state == OtaState::FAILED);
  third = installing(third, SEND, NEW);
  assert(on_start(third, NEW, Image::TRIAL, false) == Start::TRIAL);
  assert(accepted(third, Reason::NONE).over_state == OtaState::INSTALLED);
  printf("decide ok\n");
}

// On trial the box never sleeps: not from an idle check, and may_sleep(), which
// battery_sleep asks whatever it was called for, says no.
// Is the notice a download began with still on the broker?
static void test_still_held() {
  using namespace battery;
  // still_held(connected, came again on this connection, echo heard)
  assert(still_held(true, true, false) == Held::YES && still_held(true, true, true) == Held::YES);
  // The echo came and the notice didn't: withdrawn while the box was away.
  assert(still_held(true, false, true) == Held::NO);
  // No echo yet, or none at all, proves nothing.
  assert(still_held(true, false, false) == Held::UNKNOWN);
  // Nor does anything heard before the connection went.
  for (bool seen : {false, true})
    for (bool heard : {false, true}) assert(still_held(false, seen, heard) == Held::UNKNOWN);
  printf("still held ok\n");
}

// When a changed result is worth a check-in of its own.
static void test_report_due() {
  using namespace battery;
  const uint32_t t = 500000;
  // busy, nothing, busy ...: the first at once, then one a minute
  assert(report_due(OtaState::NOT_YET, false, t, 0));
  assert(!report_due(OtaState::NONE, false, t + 1000, t | 1) && !report_due(OtaState::NOT_YET, false, t + 59999, t));
  assert(report_due(OtaState::NOT_YET, false, t + 60000, t) && report_due(OtaState::NONE, false, t + 60000, t));
  // how it ended, or an answer about another send, doesn't wait
  for (OtaState s : {OtaState::INSTALLED, OtaState::WENT_BACK, OtaState::FAILED})
    assert(report_due(s, false, t + 1, t));
  assert(report_due(OtaState::NOT_YET, true, t + 1, t));
  // across the millisecond counter's wrap
  assert(!report_due(OtaState::NOT_YET, false, 58000, UINT32_MAX - 999) &&
         report_due(OtaState::NOT_YET, false, 59000, UINT32_MAX - 999));
  // weight hovering for an hour, the result changing every second
  int sent = 0;
  uint32_t last = 0;
  OtaState told = OtaState::NONE;
  for (uint32_t s = 1; s <= 3600; s++) {
    const OtaState now = s % 2 ? OtaState::NOT_YET : OtaState::NONE;
    if (now == told || !report_due(now, false, s * 1000, last)) continue;
    told = now;
    last = s * 1000;
    sent++;
  }
  assert(sent > 50 && sent <= 60);
  printf("report due ok\n");
}

static void test_no_sleep_on_trial() {
  sleep_from_firmware(5010);
  assert(battery::may_sleep());
  assert(run_boot(5010) == battery::Mode::CHECK);
  battery::on_trial() = true;
  assert(!battery::may_sleep());
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  uint32_t checks = battery::state().st.checks;
  assert(run_boot(5010) == battery::Mode::MAINTENANCE);         // idle
  assert(run_boot(5010 + 5800) == battery::Mode::MAINTENANCE);  // and with a cat in
  assert(battery::state().st.checks == checks);
  battery::on_trial() = false;
  assert(battery::may_sleep() && run_boot(5010) == battery::Mode::CHECK);
  printf("no sleep on trial ok\n");
}

// A cell that stops answering, or a total that makes no sense: said once, then
// with the ordinary heartbeats, and checked less often. It must not keep Wi-Fi on.
static void test_scale_fault() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  auto idle = [&] {
    sleep_from_firmware(5000);
    s.fault_told = false;
    s.faults_in_row = 0;
    s.since_hb_ms = 0;
    for (int i = 0; i < 30; i++) assert(run_boot(5010) == Mode::CHECK);
  };
  for (bool dead : {true, false}) {
    // An open bridge wire puts one cell at the end of its range: about 400 kg here.
    const float g = dead ? 5010 : 400000;
    idle();
    const uint32_t slept = s.st.slept, timeouts = s.st.timeouts;
    g_dead = dead;
    int64_t t0 = g_now_us;
    int full = 0, checks = 0;
    while (g_now_us - t0 < 4 * 3600 * 1000000LL) {
      const Mode m = run_boot(g);
      checks++;
      if (m == Mode::CHECK) continue;
      assert(m == Mode::HEARTBEAT);
      full++;
      sleep_from_firmware(NAN);
    }
    printf("%s for 4 h: %d full wakes, %d checks\n", dead ? "dead cell" : "total out of range", full, checks);
    assert(full >= 4 && full <= 6 && checks < 300);
    assert(s.st.slept == slept && s.st.timeouts == timeouts + checks);  // not in the idle check's figures
    // It works again: back to the usual checks, and a cat wakes it.
    g_dead = false;
    assert(run_boot(5010) == Mode::CHECK && g_sleep_us == 5000000);
    assert(run_boot(5010 + 5800) == Mode::VISIT);
  }
  // One reading out of range is a glitch, not a fault.
  idle();
  g_seq[0] = g_to_counts(5010); g_seq[1] = g_to_counts(400000); g_seq[2] = g_to_counts(5010); g_seq_n = 3; g_seq_i = 0;
  const uint32_t timeouts = s.st.timeouts;
  assert(run_boot(5010) == Mode::CHECK && s.st.timeouts == timeouts);
  g_seq_n = 0;
  // A lone timeout doesn't slow the checks down.
  s.fault_told = true;
  g_dead = true;
  assert(run_boot(5010) == Mode::CHECK && g_sleep_us == 5000000);
  g_dead = false;
  // A dead cell must not start the warm-up trace, which has no end without readings.
  s.trace_after_ms = 1;
  g_dead = true;
  assert(run_boot(5010) == Mode::CHECK);
  g_dead = false;
  s.trace_after_ms = 0;
  printf("scale fault ok\n");
}

// Everything that runs on time does so whatever the check interval is.
static void test_short_interval() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  for (uint32_t ms : {1000u, 5000u, 30000u}) {
    // The hourly check-in counts the time awake too: at 1 s that is a good part of it.
    sleep_from_firmware(5000);
    s.set.interval_ms = ms;
    s.since_hb_ms = 0;
    s.fault_told = false;
    uint32_t awake0 = s.st.sum_awake_us / 1000, n = 0;
    while (run_boot(5000) == Mode::CHECK) assert(++n < 5000);
    assert(battery::boot().mode == Mode::HEARTBEAT);
    double min = (n * double(ms) + (s.st.sum_awake_us / 1000 - awake0)) / 60000.0;
    assert(s.st.sum_awake_us / 1000 > awake0);
    assert(min > 59 && min < 61);

    // The warm-up trace waits 50 min, and no check-in warms the cells meanwhile.
    sleep_from_firmware(5000);
    s.set.interval_ms = ms;
    s.since_hb_ms = 3000000;
    s.trace_after_ms = 3000000;
    const uint32_t hb = s.st.heartbeats;
    awake0 = s.st.sum_awake_us / 1000, n = 0;
    while (run_boot(5000) == Mode::CHECK) assert(++n < 5000);
    assert(battery::boot().mode == Mode::WARMUP_TRACE && s.trace_after_ms == 0 && s.st.heartbeats == hb);
    min = (n * double(ms) + (s.st.sum_awake_us / 1000 - awake0)) / 60000.0;
    assert(min > 49 && min < 51);
  }
  // Disturbed on the way: the wait starts again once it is back asleep.
  sleep_from_firmware(5000);
  s.since_hb_ms = 0;
  s.trace_after_ms = 3000000;
  for (int i = 0; i < 300; i++) assert(run_boot(5000) == Mode::CHECK);
  assert(run_boot(5000 + 5800) == Mode::VISIT);
  sleep_from_firmware(5000);
  for (int i = 0; i < 400; i++) assert(run_boot(5000) == Mode::CHECK);
  s.trace_after_ms = 0;
  s.since_hb_ms = 0;
  printf("short interval ok\n");
}

// The Sleep Status line names what really is in the way, and debug mode ends by itself.
static void test_sleep_status() {
  using battery::Mode;
  using battery::Rest;
  auto line = [](const battery::SleepFacts &f) {
    char b[160];
    battery::sleep_status(b, sizeof b, f);
    return std::string(b);
  };
  battery::SleepFacts ok{};
  ok.mode = Mode::VISIT;
  ok.calibrated = ok.rest_long = ok.wifi = ok.broker = ok.network_done = true;
  ok.rest = Rest::EMPTY;
  auto f = ok;
  f.would_sleep = "idle";
  assert(line(f) == "Going to sleep (idle)");
  f.debug = true;
  assert(line(f) == "Debug on. Would sleep now (idle)");
  f.uploading = true;
  assert(line(f).find("uploaded") != std::string::npos);
  f = ok, f.calibrated = false;
  assert(line(f) == "Awake: scale not calibrated");
  f = ok, f.mode = Mode::MAINTENANCE, f.maint_left_min = 7;
  assert(line(f) == "Awake: maintenance, 7 min left");
  f.debug = true;
  assert(line(f) == "Debug on. Without it, awake: maintenance, 7 min left");
  f = ok, f.held = true;
  assert(line(f) == "Awake: held by cmd/maintenance");
  f = ok, f.rest = Rest::BUSY, f.rest_long = false, f.visit_open = true, f.active = true;
  assert(line(f) == "Awake: visit open");
  f.visit_open = false;
  assert(line(f) == "Awake: movement on the scale");
  f = ok, f.rest = Rest::MOVED, f.off_g = 62;
  assert(line(f) == "Awake: scale +60 g off empty");
  f = ok, f.rest = Rest::SILENT, f.rest_long = false, f.missing_mask = 4;
  assert(line(f) == "Awake: no usable reading (cells 0x4)");
  f = ok, f.rest_long = false;
  assert(line(f) == "Awake: scale settling");
  f = ok, f.network_done = false, f.visits_waiting = 2;
  assert(line(f) == "Awake: sending, 2 visits waiting");
  f.broker = false;
  assert(line(f) == "Awake: no broker, 2 visits to send");
  f.wifi = false;
  assert(line(f) == "Awake: no Wi-Fi, 2 visits to send");
  char tiny[8];
  battery::sleep_status(tiny, sizeof tiny, f);
  assert(strlen(tiny) == 7);
  assert(!battery::debug_over(0, NAN) && !battery::debug_over(0, 0.0f) && !battery::debug_over(719, 3.9f));
  assert(battery::debug_over(720, NAN) && battery::debug_over(1, 3.4f));
  printf("sleep status ok\n");
}

// What /status shows: never a number where there is none.
static void test_status_page() {
  using battery::Rest;
  assert(!strcmp(battery::charging_str(2.1f, 4.0f), "yes") && !strcmp(battery::charging_str(-1.0f, 4.0f), "no"));
  assert(!strcmp(battery::charging_str(0.2f, 4.0f), "unsure") && !strcmp(battery::charging_str(NAN, 4.0f), "unknown"));
  assert(!strcmp(battery::charging_str(2.0f, NAN), "unknown") && !strcmp(battery::charging_str(2.0f, 0.0f), "unknown"));
  auto json = [](const battery::StatusFacts &f) {
    char b[battery::STATUS_LEN];
    battery::status_json(b, sizeof b, f);
    return std::string(b);
  };
  auto has = [](const std::string &s, const char *part) { return s.find(part) != std::string::npos; };
  battery::StatusFacts f{};
  f.kg = 4.321f, f.battery_pct = 85.2f, f.battery_v = 4.051f, f.rate = -0.8f, f.battery_age_s = 40, f.left_min = 6;
  f.sleep = "Awake: maintenance, 6 min left";
  f.why.calibrated = f.why.wifi = true;
  f.why.rest = Rest::EMPTY;
  assert(json(f) == "{\"kg\":4.321,\"scale\":\"Empty, steady\",\"pct\":85,\"v\":4.05,\"rate\":-0.8,\"charging\":\"no\","
                    "\"age\":40,\"sleep\":\"Awake: maintenance, 6 min left\",\"left\":6,\"pending\":0,\"wifi\":true}");
  auto g = f;
  g.battery_v = g.battery_pct = g.rate = NAN, g.battery_age_s = -1;
  assert(has(json(g), "\"pct\":null,\"v\":null,\"rate\":null,\"charging\":\"unknown\",\"age\":null"));
  g = f, g.why.calibrated = false;
  assert(has(json(g), "\"kg\":null,\"scale\":\"Not calibrated yet\""));
  g = f, g.why.rest = Rest::SILENT, g.why.missing_mask = 0xA;
  assert(has(json(g), "\"kg\":null,\"scale\":\"No usable reading: check cell 2 4\""));
  g = f, g.kg = NAN, g.why.rest = Rest::BUSY, g.why.visit_open = true;
  assert(has(json(g), "\"kg\":null,\"scale\":\"Visit in progress\""));
  // The longest it can get still fits.
  std::string longest(159, 'x');
  g = f, g.kg = -99999.999f, g.battery_age_s = 2147483, g.left_min = 9999, g.pending = 99999, g.rate = -6815.7f;
  g.sleep = longest.c_str(), g.why.wifi = false, g.why.rest = Rest::MOVED;
  assert(json(g).back() == '}' && json(g).size() < battery::STATUS_LEN - 1);
  printf("status page ok\n");
}

// The cold offset is learned from an undisturbed box only.
static void test_learning_disturbed() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  auto cold = [](int i) { return i < 12 ? 7 + 8 * i / 12.0f : 15.0f; };
  for (float step : {-34.0f, 34.0f, -60.0f, 80.0f}) {
    battery::boot().mode = Mode::HEARTBEAT;
    sleep_from_firmware(5000);
    s.fault_told = false;
    s.since_hb_ms = 0;
    for (int i = 1; i <= 40; i++) assert(run_boot(5000 + cold(i)) == Mode::CHECK);
    assert(std::fabs(s.cold_off_g - 15) < 0.5);
    sleep_from_firmware(5000);
    for (int i = 1; i < 20 + battery::STEP_CHECKS; i++)
      assert(run_boot(5000 + cold(i) + (i > 20 ? step : 0)) == Mode::CHECK);
    assert(std::fabs(s.cold_off_g - 15) < 0.5);
    assert(std::fabs(battery::boot().est_warm_g - 5000) < 1);  // where it stood; the step is for the firmware to judge
  }
  printf("learning with a disturbed box ok\n");
}

// May the box go to sleep, as far as the scale is concerned?
static void test_rest() {
  using battery::Rest;
  using battery::rest_of;
  const float NEAR = 50, TARE = 5000;
  auto at = [&](float off, float slept_at, bool judged) {
    return rest_of({true, false, false, judged, off, TARE + off, slept_at}, NEAR);
  };
  assert(at(0, 5000, false) == Rest::EMPTY && at(-49, 5000, false) == Rest::EMPTY && at(49, NAN, true) == Rest::EMPTY);
  // Scooped or topped up while asleep: something to judge first.
  assert(at(-60, 5000, false) == Rest::MOVED && at(80, 5000, false) == Rest::MOVED && at(300, NAN, false) == Rest::MOVED);
  // The same after a visit, or if it went to sleep like that: the tare is wrong
  // until it is judged, and judging it sets the tare.
  assert(at(-60, 5000, true) == Rest::MOVED && at(-60, 4940, false) == Rest::MOVED && at(80, 5080, true) == Rest::MOVED);
  // Judged, and still not back: the box is off the scale.
  assert(at(-3000, 5000, true) == Rest::AWAY);
  // It already stood like this when it went to sleep: nothing new.
  assert(at(-3000, 2000, false) == Rest::KNOWN && at(-3000, 2040, true) == Rest::KNOWN);
  assert(at(-3000, 2060, false) == Rest::MOVED);
  // Off the scale, and something light lies there or was taken off: judging that
  // keeps the old tare too, so once is enough, and not again at every heartbeat.
  auto bare = [&](float off, float slept_at, bool judged) {
    return rest_of({true, false, false, judged, off, 100 + off, slept_at, true}, NEAR);
  };
  for (float off : {80.0f, 300.0f, -400.0f}) {
    assert(bare(off, 100, false) == Rest::MOVED && bare(off, NAN, false) == Rest::MOVED);
    assert(bare(off, 100, true) == Rest::AWAY && bare(off, NAN, true) == Rest::AWAY);
    assert(bare(off, 100 + off, false) == Rest::KNOWN);
  }
  // Anything going on, or a cat on it.
  assert(rest_of({true, true, false, false, 0, TARE, TARE}, NEAR) == Rest::BUSY);
  assert(rest_of({true, false, true, false, 0, TARE, TARE}, NEAR) == Rest::BUSY);
  // No usable reading, whatever the last one was.
  assert(rest_of({false, false, false, false, NAN, NAN, TARE}, NEAR) == Rest::SILENT);
  assert(rest_of({false, false, true, false, 5800, 10800, TARE}, NEAR) == Rest::SILENT);
  assert(rest_of({false, true, true, false, 5800, 10800, TARE}, NEAR) == Rest::SILENT);
  // How long each has to last.
  battery::RestTimer t;
  assert(!t.lasted(Rest::EMPTY, 1000, false) && !t.lasted(Rest::EMPTY, 5999, false) && t.lasted(Rest::EMPTY, 6000, false));
  assert(!t.lasted(Rest::BUSY, 7000, false) && !t.lasted(Rest::BUSY, 99999999, false));
  assert(!t.lasted(Rest::EMPTY, 100000000, false) && t.lasted(Rest::EMPTY, 100005000, false));
  t = {};
  assert(!t.lasted(Rest::AWAY, 0, false) && !t.lasted(Rest::AWAY, 1799999, false) && t.lasted(Rest::AWAY, 1800001, false));
  t = {};  // no readings: soon, but an open visit first gets the time to close by itself
  assert(!t.lasted(Rest::SILENT, 0, true) && !t.lasted(Rest::SILENT, 100000, true) && t.lasted(Rest::SILENT, 200000, true));
  t = {};
  assert(!t.lasted(Rest::SILENT, 0, false) && t.lasted(Rest::SILENT, 5001, false));
  t = {};  // across the wrap of millis()
  assert(!t.lasted(Rest::KNOWN, UINT32_MAX - 1000, false) && t.lasted(Rest::KNOWN, 4500, false));
  printf("rest ok\n");
}

static void test_clock() {
  // A month in, the next boot measures the slow clock differently: only what
  // passes from then on may count at the new rate.
  const int64_t back = g_now_us;
  g_now_us += 30LL * 86400 * 1000000;
  const uint32_t before = battery::now_ms();
  recalibrate(8);
  assert(battery::now_ms() - before < 10);
  g_now_us += 7000000;
  const uint32_t passed = battery::now_ms() - before;
  assert(passed >= 7990 && passed <= 8010);
  recalibrate(7);
  g_now_us = back;
  g_rtc_ticks = rtc_time_get();
  printf("clock ok\n");
}
static void test_last_look() {
  using battery::StayUp;
  // forced, visit open then / now, usable reading, level then / now
  auto look = [](bool forced, bool was_open, bool open, bool answers, float from_g, float now_g) {
    return battery::last_look({forced, was_open, open, answers, from_g, now_g}, 50);
  };
  assert(look(false, false, false, true, 5000, 5012) == StayUp::NO);
  // A cat stepped on, or something was taken off, since it decided to sleep.
  assert(look(false, false, false, true, 5000, 8200) == StayUp::MOVED);
  assert(look(false, false, false, true, 5000, 4900) == StayUp::MOVED);
  assert(look(false, false, true, true, 5000, 5012) == StayUp::VISIT);
  // Dead cells must not keep it up, nor an unknown level.
  assert(look(false, false, false, false, 5000, 400000) == StayUp::NO);
  assert(look(false, false, false, true, NAN, 5000) == StayUp::NO);
  // Sleep Now with a visit open: it was open already.
  assert(look(false, true, true, true, 9000, 9010) == StayUp::NO);
  // The battery guard is final: a restless cat would hold it off for ever.
  assert(look(true, true, true, true, 9000, 9300) == StayUp::NO);
  // What it stores is the level it decided on, so the first check sees the cat.
  sleep_from_firmware(5000);
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  assert(run_boot(8200) == battery::Mode::VISIT);
  printf("last look ok\n");
}
static void test_trace_limit() {
  auto &t = battery::trace();
  auto start = [&] {
    t = battery::Trace{};
    battery::boot() = battery::Boot{};
    battery::boot().mode = battery::Mode::WARMUP_TRACE;
    battery::boot().powerup_us = g_now_us;
  };
  // A cell stops answering after 40 s: no more readings, so nothing ends it.
  start();
  const int64_t t0 = g_now_us;
  int gave_up_at = 0;
  for (int i = 1; i <= 300 && !gave_up_at; i++) {
    g_now_us = t0 + i * 1000000LL;
    if (i < 40) assert(!battery::trace_sample(5000, 120));
    if (battery::trace_gave_up(120)) gave_up_at = i;
  }
  assert(gave_up_at > 120 && gave_up_at <= 160);
  assert(strlen(t.report) > 0);
  assert(!battery::trace_gave_up(120) && !battery::trace_sample(5000, 120));  // said once, and over
  // One that works ends by itself.
  start();
  const int64_t t1 = g_now_us;
  bool done = false;
  for (int i = 1; i <= 300; i++) {
    g_now_us = t1 + i * 1000000LL;
    done |= battery::trace_sample(5000, 120);
    assert(!battery::trace_gave_up(120));
  }
  assert(done);
  // Not on any other wake.
  start();
  battery::boot().mode = battery::Mode::HEARTBEAT;
  g_now_us += 300 * 1000000LL;
  assert(!battery::trace_gave_up(120));
  battery::boot() = battery::Boot{};
  printf("trace limit ok\n");
}
static uint32_t g_guard_ms;
static void test_sleep_guard() {
  using namespace battery;
  // Armed only for the image that is on probation, not for the one that came back.
  OtaRecord r = accepted(installing(OtaRecord{}, "a1b2c3d4", "0000aaaa"), Reason::NONE);
  assert(on_probation(r, "0000aaaa") && !on_probation(r, "0000bbbb"));
  assert(!on_probation(proven(r), "0000aaaa") && !on_probation(OtaRecord{}, "0000aaaa"));
  assert(!on_probation(accepted(r, Reason::CRASH), "0000aaaa"));
  // It never wakes: the watchdog's resets count as crashes, and the third undoes it.
  for (int i = 0; i < 2; i++) assert(on_start(r, "0000aaaa", Image::SETTLED, false, true, true) == Start::NORMAL);
  assert(on_probation(r, "0000aaaa"));
  assert(on_start(r, "0000aaaa", Image::SETTLED, false, true, true) == Start::GO_BACK);
  assert(on_start(r, "0000bbbb", Image::SETTLED, false) == Start::NORMAL && r.state == OtaState::WENT_BACK);
  assert(!on_probation(r, "0000bbbb"));
  // Every sleep sets it, well past the time to wake; without a hook nothing happens.
  sleep_watchdog() = [](uint32_t ms) { g_guard_ms = ms; };
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  sleep_from_firmware(5000);
  assert(g_guard_ms >= 5000 + 60000 && g_guard_ms < 120000);
  g_guard_ms = 0;
  assert(run_boot(5010) == Mode::CHECK && g_guard_ms >= 65000);
  sleep_watchdog() = nullptr;
  g_guard_ms = 0;
  assert(run_boot(5010) == Mode::CHECK && g_guard_ms == 0);
  printf("sleep guard ok\n");
}
static void test_plausible_coef() {
  using battery::plausible_coef;
  assert(plausible_coef(-52830) && plausible_coef(20000));
  assert(!plausible_coef(10) && !plausible_coef(-300) && !plausible_coef(0) && !plausible_coef(1));
  assert(!plausible_coef(NAN) && !plausible_coef(INFINITY));
  printf("plausible calibration ok\n");
}
/** 40 quiet checks: warm at 5000 g, a cold offset of 15 g learned. */
static void quiet_night() {
  battery::state().step_wakes = 0;
  battery::boot().mode = battery::Mode::HEARTBEAT;
  battery::state().since_warm_ms = 3600000;  // an hour asleep before this check-in
  sleep_from_firmware(5000);
  battery::state().fault_told = false;
  battery::state().since_hb_ms = 0;
  for (int i = 0; i < 40; i++) assert(run_boot(5015) == battery::Mode::CHECK);
  assert(std::fabs(battery::state().cold_off_g - 15) < 0.1);
}
// Scooped or topped up by less than the Wake Threshold while asleep: judged now,
// not at the next check-in, or a visit before that is measured from the wrong level.
static void test_step_asleep() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  for (float step : {-32.0f, 45.0f, -60.0f, 99.0f}) {
    quiet_night();
    const uint32_t wakes = s.st.visit_wakes;
    for (int i = 1; i < battery::STEP_CHECKS; i++) assert(run_boot(5015 + step) == Mode::CHECK);
    assert(run_boot(5015 + step) == Mode::VISIT && battery::boot().step && s.st.visit_wakes == wakes + 1);
    assert(std::fabs(battery::boot().wake_reading_g - (5015 + step)) < 0.1);
    assert(std::fabs(battery::boot().est_warm_g - 5000) < 0.5);  // judged from where it stood
  }
  // It has to last: back in between, or to the other side, and the count starts again.
  quiet_night();
  for (int round = 0; round < 5; round++) {
    for (int i = 1; i < battery::STEP_CHECKS; i++) assert(run_boot(5015 - 60) == Mode::CHECK);
    assert(run_boot(round & 1 ? 5015 : 5015 + 60) == Mode::CHECK);
  }
  // Nor does drift, however far it goes in the end.
  quiet_night();
  for (int i = 1; i <= 400; i++) assert(run_boot(5015 - i * 0.5f) == Mode::CHECK);
  // A cat is a cat, not a step.
  quiet_night();
  assert(run_boot(5015 - 60) == Mode::CHECK);
  assert(run_boot(5015 + 5400) == Mode::VISIT && !battery::boot().step);
  // At most so many between two check-ins, whatever the scale does.
  quiet_night();
  int woke = 0;
  float level = 5015;
  for (int i = 0; i < 500; i++) {
    if (i % 20 == 0) level += i % 40 ? 60 : -60;
    if (run_boot(level) == Mode::VISIT) {
      woke++;
      sleep_from_firmware(level - 15);
    }
  }
  assert(woke == battery::STEP_WAKES);
  s.since_hb_ms = 3600000;
  assert(run_boot(level) == Mode::HEARTBEAT);
  sleep_from_firmware(level - 15);
  assert(s.step_wakes == 0);
  // Not while the warm-up trace waits: a full wake would warm the cells.
  quiet_night();
  s.trace_after_ms = 100000000;
  for (int i = 0; i < 30; i++) assert(run_boot(5015 - 60) == Mode::CHECK);
  s.trace_after_ms = 0;
  printf("step while asleep ok\n");
}
// weighing6: a change before the first check after falling asleep.
static void test_first_check_off() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  quiet_night();
  battery::boot().mode = Mode::HEARTBEAT;
  sleep_from_firmware(5000);
  for (int i = 1; i < battery::STEP_CHECKS; i++) {
    assert(run_boot(4940 + 10) == Mode::CHECK);
    assert(std::isnan(s.base_g));  // no baseline from a box that isn't where it was left
  }
  assert(run_boot(4950) == Mode::VISIT && battery::boot().step);
  assert(std::fabs(battery::boot().est_warm_g - 5000) < 0.1);
  // If the learned offset is what's wrong, it can't stay: it is learned afresh.
  sleep_from_firmware(5000);
  assert(std::isnan(s.cold_off_g));
  for (int i = 0; i < 40; i++) assert(run_boot(4950) == Mode::CHECK);
  assert(std::fabs(s.cold_off_g + 50) < 0.1);
  // Never learned yet: a large offset is no change.
  sleep_from_firmware(5000);
  s.cold_off_g = NAN;
  for (int i = 0; i < 40; i++) assert(run_boot(5040) == Mode::CHECK);
  assert(std::fabs(s.cold_off_g - 40) < 0.1);
  printf("first check off ok\n");
}
// sleep21: a repaired cell is no longer named, once it has been.
static void test_mended_cell() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  quiet_night();
  g_dead = true;
  assert(run_boot(5015) == Mode::HEARTBEAT && s.missing_mask == 0xF);
  sleep_from_firmware(NAN);
  assert(run_boot(5015) == Mode::CHECK && s.missing_mask == 0xF);
  g_dead = false;
  // It works again, for now. The next check-in still names it: the app tells a
  // loose wire by the number of misses, and which cell by this.
  assert(run_boot(5015) == Mode::CHECK && s.missing_mask == 0xF);
  sleep_from_firmware(5000);
  assert(run_boot(5015) == Mode::CHECK && s.missing_mask == 0);
  printf("mended cell ok\n");
}

/** The firmware goes to sleep after a wake of this kind, and checks 40 times. */
static void sleep_and_check(battery::Mode after, bool visit_seen, float warm_g, float checks_g) {
  battery::boot().mode = after;
  battery::boot().visit_seen = visit_seen;
  sleep_from_firmware(warm_g);
  battery::state().since_hb_ms = 0;
  battery::state().fault_told = false;
  for (int i = 0; i < 40; i++) assert(run_boot(checks_g) == battery::Mode::CHECK);
}
// A level that still sinks after a visit is no cold offset.
static void test_offset_only_after_check_in() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  auto offset_is = [&](float g) { return std::fabs(s.cold_off_g - g) < 0.1; };
  auto est_is = [&](float g) { return std::fabs(battery::boot().est_warm_g - g) < 0.1; };
  // Unknown, as after a power cut: learned from whatever comes first, and again until a quiet check-in.
  s.cold_off_g = NAN;
  s.offset_sure = false;
  sleep_and_check(Mode::VISIT, true, 5000, 4986);
  assert(offset_is(-14));
  sleep_and_check(Mode::VISIT, true, 5000, 5004);
  assert(offset_is(4) && est_is(5000));
  sleep_and_check(Mode::HEARTBEAT, false, 5000, 5006);
  assert(offset_is(6));
  // After a visit the level sinks 20 g: the offset stays, and the zero follows the level.
  sleep_and_check(Mode::VISIT, true, 5000, 4986);
  assert(offset_is(6) && est_is(4980));
  // A visit that began during a check-in is a visit.
  sleep_and_check(Mode::HEARTBEAT, true, 5000, 4986);
  assert(offset_is(6) && est_is(4980));
  // After a quiet check-in it is learned again.
  sleep_and_check(Mode::HEARTBEAT, false, 5000, 5008);
  assert(offset_is(8) && est_is(5000));
  // Maintenance is no check-in: somebody was at the box.
  sleep_and_check(Mode::MAINTENANCE, false, 5000, 4990);
  assert(offset_is(8));
  // Not after one that came right after a visit: the level still sinks.
  for (int checks : {6, 30}) {  // 30 s, 2.5 min
    battery::boot().mode = Mode::VISIT;
    battery::boot().visit_seen = true;
    sleep_from_firmware(5000);
    for (int i = 0; i < checks; i++) assert(run_boot(4995) == Mode::CHECK);
    sleep_and_check(Mode::HEARTBEAT, false, 4990, 4980);
    assert(offset_is(8));
  }
  // Too short a sleep to learn from changes nothing.
  battery::boot().mode = Mode::HEARTBEAT;
  sleep_from_firmware(5000);
  for (int i = 0; i < 5; i++) assert(run_boot(5020) == Mode::CHECK);
  assert(offset_is(8));
  printf("offset only after a check-in ok\n");
}
// However far the level sinks, bit by bit, the zero goes with it.
static void test_zero_follows_long_sink() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  s.cold_off_g = NAN;
  sleep_and_check(Mode::VISIT, true, 5000, 5006);
  sleep_and_check(Mode::HEARTBEAT, false, 5000, 5006);
  assert(s.offset_sure);
  battery::boot().mode = Mode::VISIT;
  battery::boot().visit_seen = true;
  sleep_from_firmware(5000);
  s.since_hb_ms = 0;
  for (int i = 1; i <= 300; i++) assert(run_boot(5006 - 60 * (1 - std::exp(-i / 60.0f))) == Mode::CHECK);
  assert(std::fabs(battery::boot().est_warm_g - 4940) < 1);
  printf("zero follows a long sink ok\n");
}
// 35 g of sinking looks like a step from the first check on. It wakes the box, but says nothing about the offset.
static void test_sinking_step_keeps_offset() {
  using battery::Mode;
  auto &s = battery::state();
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  auto step_after = [&](Mode after) {
    s.cold_off_g = NAN;
    s.step_wakes = 0;
    sleep_and_check(Mode::VISIT, true, 5000, 5006);
    sleep_and_check(Mode::HEARTBEAT, false, 5000, 5006);
    battery::boot().mode = after;
    battery::boot().visit_seen = after == Mode::VISIT;
    sleep_from_firmware(5000);
    for (int i = 1; i < battery::STEP_CHECKS; i++) assert(run_boot(4965) == Mode::CHECK);
    assert(run_boot(4965) == Mode::VISIT && battery::boot().step_from_start);
    sleep_from_firmware(4965);
  };
  step_after(Mode::VISIT);
  assert(std::fabs(s.cold_off_g - 6) < 0.1);
  step_after(Mode::HEARTBEAT);
  assert(std::isnan(s.cold_off_g));
  // One that no quiet sleep has confirmed is not worth keeping.
  sleep_and_check(Mode::VISIT, true, 5000, 5006);
  s.step_wakes = 0;
  battery::boot().visit_seen = true;
  sleep_from_firmware(5000);
  for (int i = 0; i < battery::STEP_CHECKS; i++) run_boot(4965);
  assert(battery::boot().step_from_start);
  sleep_from_firmware(4965);
  assert(std::isnan(s.cold_off_g));
  printf("sinking keeps the offset ok\n");
}

static void test_wake_threshold() {
  assert(battery::wake_threshold(30, 100) == 30 && battery::wake_threshold(250, 100) == 250);
  assert(battery::wake_threshold(29.9f, 100) == 100 && battery::wake_threshold(NAN, 100) == 100);
  printf("wake threshold ok\n");
}
int main() {
  using battery::Mode;
  // BATTERY_TEST=<name>: only that one, of those that need nothing from the rest.
  if (const char *only = getenv("BATTERY_TEST")) {
    g_cause = 0;
    run_boot(5000);
    if (!strcmp(only, "step_asleep")) return test_step_asleep(), 0;
    if (!strcmp(only, "first_check_off")) return test_first_check_off(), 0;
    if (!strcmp(only, "offset")) return test_offset_only_after_check_in(), 0;
    if (!strcmp(only, "long_sink")) return test_zero_follows_long_sink(), 0;
    if (!strcmp(only, "sinking")) return test_sinking_step_keeps_offset(), 0;
    if (!strcmp(only, "mended_cell")) return test_mended_cell(), 0;
    return 2;
  }
  // power-on: maintenance
  g_cause = 0;
  assert(run_boot(5000) == Mode::MAINTENANCE);
  sleep_from_firmware(5000);  // warm level 5000 g
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  // cold offset +15 g: idle checks, offset ramps 7 -> 15 g over a minute
  int wakes = 0;
  for (int i = 1; i <= 40; i++) {
    float off = i < 12 ? 7 + 8 * i / 12.0f : 15;
    Mode m = run_boot(5000 + off);
    if (m != Mode::CHECK) { printf("unexpected wake %d at check %d\n", (int) m, i); wakes++; }
  }
  auto &s = battery::state();
  printf("after 40 idle checks: base %.1f, cold_off %.1f (learn_n %d), est_warm %.1f, checks %u\n",
         s.base_g, s.cold_off_g, s.learn_n, battery::boot().est_warm_g, s.st.checks);
  assert(wakes == 0 && std::fabs(s.cold_off_g - 15) < 0.5);
  // slow drift +10 g over 20 checks: no wake, est_warm follows
  for (int i = 1; i <= 20; i++) assert(run_boot(5015 + i * 0.5f) == Mode::CHECK);
  printf("after drift: base %.1f est_warm %.1f\n", s.base_g, battery::boot().est_warm_g);
  // 80 g change: no wake
  assert(run_boot(5025 + 80) == Mode::CHECK);
  // glitch: one sample -3046 g then normal -> false wake, sleep
  {
    // discard ok, second read glitched -3046 g, confirm normal: false wake, back to sleep
    uint32_t f0 = s.st.false_wakes;
    g_seq[0] = g_to_counts(5040); g_seq[1] = g_to_counts(5040 - 3046); g_seq[2] = g_to_counts(5040); g_seq_n = 3; g_seq_i = 0;
    assert(run_boot(5040) == Mode::CHECK);
    g_seq_n = 0;
    assert(s.st.false_wakes == f0 + 1);
    printf("glitch: false wake counted, slept\n");
  }
  // a conversion finishing mid-read (cell 3 DOUT low after it): sample dropped, the next one used, no wake
  {
    uint32_t l0 = s.st.late_reads;
    g_late_n = 1;
    assert(run_boot(5025) == Mode::CHECK);
    assert(s.st.late_reads == l0 + 1 && g_late_n == 0);
    printf("late read: dropped and retried, slept\n");
  }
  // cat steps in: 5.8 kg
  Mode m = run_boot(5025 + 5800);
  printf("cat: mode %s, wake reading %.0f, est_warm %.1f\n", battery::mode_str(m), battery::boot().wake_reading_g, battery::boot().est_warm_g);
  assert(m == Mode::VISIT);
  // firmware handles visit, goes to sleep with warm level +30 g pee (corrected)
  sleep_from_firmware(5010 + 30);
  assert(std::isnan(s.base_g));
  Mode m2 = run_boot(5040 + 7);
  printf("first check after visit: %s base %.1f (ref warm %.1f + cold %.1f)\n", battery::mode_str(m2), s.base_g, s.warm_g, s.cold_off_g);
  assert(m2 == Mode::CHECK);
  // lid lifted: -490 g
  assert(run_boot(5040 + 15 - 490) == Mode::VISIT);
  // heartbeat after an hour of idle
  sleep_from_firmware(4550);
  int hb = 0;
  for (int i = 0; i < 800 && !hb; i++) { if (run_boot(4550 + 15) == Mode::HEARTBEAT) hb = i + 1; }
  // 64 checks came before this stretch. The time awake counts too.
  const double cycle_s = 5 + s.st.sum_awake_us / 1e6 / s.st.slept, hb_min = (64 + hb) * cycle_s / 60;
  printf("heartbeat after %d checks (%.1f min)\n", 64 + hb, hb_min);
  assert(hb && hb_min > 59 && hb_min < 61);
  char buf[256]; battery::summary(buf, sizeof buf); printf("%s\n", buf);
  test_litter();
  test_stats_json();
  battery::log_ring(3);
  // HX711 missing: heartbeat (report), not maintenance
  g_dead = true; Mode md = run_boot(0); g_dead = false;
  assert(s.missing_mask == 0x0F);
  s.fault_told = false;
  // a cell whose DOUT stays low after every read (shorted wire): times out too, no hang
  g_late_n = 1000; Mode ms = run_boot(4565); g_late_n = 0;
  printf("stuck-low cell: %s, missing mask 0x%X\n", battery::mode_str(ms), s.missing_mask);
  assert(ms == Mode::HEARTBEAT && s.missing_mask == 0x04);
  printf("dead HX711: %s, timeouts %u\n", battery::mode_str(md), s.st.timeouts);
  assert(md == Mode::HEARTBEAT);
  // warm-up correction share
  printf("share 0/5/20/45/60: %.2f %.2f %.2f %.2f %.2f\n", battery::warmup_share(0), battery::warmup_share(5), battery::warmup_share(20), battery::warmup_share(45), battery::warmup_share(60));
  // heartbeat interval from the setting in minutes, with the fallback
  assert(battery::heartbeat_s(720, 60) == 43200 && battery::heartbeat_s(NAN, 60) == 3600 && battery::heartbeat_s(1, 60) == 3600);
  test_echo();
  test_broker_confirms();
  test_ship_grace();
  test_check_in_due();
  test_self_test();
  test_probation();
  test_ota_record();
  test_notice();
  test_decide();
  test_still_held();
  test_report_due();
  test_no_sleep_on_trial();
  test_scale_fault();
  test_short_interval();
  test_sleep_status();
  test_status_page();
  test_learning_disturbed();
  test_offset_only_after_check_in();
  test_sinking_step_keeps_offset();
  test_zero_follows_long_sink();
  test_rest();
  test_clock();
  test_last_look();
  test_trace_limit();
  test_sleep_guard();
  test_step_asleep();
  test_first_check_off();
  test_mended_cell();
  test_plausible_coef();
  test_wake_threshold();
  printf("ALL OK\n");
}
