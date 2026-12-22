#include "idf_stub.h"
int64_t g_now_us; float g_weight_counts; int g_sck, g_bit;
float g_seq[8]; int g_seq_n, g_seq_i; bool g_dead;
int g_cause; jmp_buf g_sleep_jmp; uint64_t g_sleep_us;
int g_state; uint32_t g_cdata[4]; int g_late_n;
#include "box2_power.h"
#include <cassert>
#include <cfloat>
#include <cmath>
#include <map>
#include <string>
// scale: 0 kg = 100000 counts, 20000 counts/kg -> 1 g = 20 counts
static const float TARE = 100000, COEF = 20000;
static float g_to_counts(float g) { return TARE + g / 1000.0f * COEF; }
// Run one boot; returns mode (CHECK if it slept)
static box2::Mode run_boot(float weight_g) {
  g_weight_counts = g_to_counts(weight_g);
  g_state = 0; g_bit = 0;
  box2::boot() = box2::Boot{};
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return box2::Mode::CHECK; }
  box2::Mode m = box2::early_check({{1, 3, 7, 8}, 2, 4, 0});
  return m;
}
static void sleep_from_firmware(float warm_g) {
  box2::Settings set{TARE, COEF, 5000, 100, 3600, 0, true, true, {1.1f, 0.9f, 1.0f, 1.0f}};
  box2::before_sleep(set, warm_g);
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return; }
  box2::enter_sleep(5000);
}
// The stats are one flat JSON object of strings, numbers and nulls. Returns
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
static void test_stats_json() {
  box2::CheckIn c{};
  c.heartbeat_s = 3600;
  c.pending = 0;
  box2::build_info(c);
  static char js[box2::STATS_LEN];
  box2::stats_json(js, sizeof js, NAN, NAN, -60, c);
  auto m = parse_flat_json(js);
  assert(!m.empty());
  assert(m.at("kind") == "\"litterbox\"" && m.at("at") == "null" && m.at("heartbeat_s") == "3600");
  assert(m.at("pending") == "0" && m.at("project") == "\"litterbox-2\"" && m.at("chip") == "9");
  assert(m.at("slot") == "2031616" && m.at("fw") == "\"7be20312\"");
  assert(m.at("ota_send") == "null" && m.at("ota_result") == "null" && m.at("ota_reason") == "null");
  // Integers print exactly, whatever their size: a float holds Unix time only
  // to the nearest 128 s.
  for (uint32_t at : {1798000001u, 1798000065u}) {
    box2::CheckIn x = c;
    x.at = at;
    x.heartbeat_s = x.chip = x.slot = 16777217u;  // the first integer a float can't hold
    x.pending = 16777217;
    box2::stats_json(js, sizeof js, 3.9f, 80, -60, x);
    auto n = parse_flat_json(js);
    assert(n.at("at") == std::to_string(at));
    assert(n.at("heartbeat_s") == "16777217" && n.at("pending") == "16777217");
    assert(n.at("chip") == "16777217" && n.at("slot") == "16777217");
  }

  // Every field at its longest.
  box2::State saved = box2::state();
  box2::Boot saved_boot = box2::boot();
  box2::State &s = box2::state();
  s.base_g = s.warm_g = s.cold_off_g = -FLT_MAX;
  s.st.checks = s.st.visit_wakes = s.st.false_wakes = s.st.timeouts = s.st.late_reads = UINT32_MAX;
  s.st.heartbeats = s.st.full_wakes = s.st.max_awake_us = s.st.min_awake_us = UINT32_MAX;
  s.st.slept = 1;
  s.st.sum_awake_us = s.st.sum_wake_us = s.st.sum_ready_us = s.st.full_awake_ms = UINT64_MAX;
  s.missing_mask = 255;
  s.set.interval_ms = UINT32_MAX;
  s.set.wake_g = -FLT_MAX;
  box2::boot().mode = box2::Mode::WARMUP_TRACE;
  box2::boot().cause = INT32_MIN;
  box2::boot().wake_us = UINT32_MAX;
  box2::boot().wake_reading_g = -FLT_MAX;
  c.at = c.heartbeat_s = c.chip = c.slot = UINT32_MAX;
  c.pending = INT32_MIN;
  c.project = "0123456789012345678901234567890";  // the 31 characters an image header holds
  c.fw = "ffffffff";
  c.ota_send = "ffffffff";
  c.ota_result = "went_back";
  c.ota_reason = "download";
  box2::stats_json(js, sizeof js, -FLT_MAX, -FLT_MAX, -FLT_MAX, c);
  m = parse_flat_json(js);
  assert(!m.empty());
  assert(m.at("ota_reason") == "\"download\"" && m.at("project").size() == 33);
  assert(m.count("rssi") && m.count("battery_pct") && m.size() == 37);
  printf("longest stats: %zu of %zu bytes, %zu fields\n", strlen(js), sizeof js, m.size());
  // A buffer too small cuts fields, but never writes past its end.
  char small[64 + 16];
  memset(small, 0x5A, sizeof small);
  box2::stats_json(small, 64, -FLT_MAX, -FLT_MAX, -FLT_MAX, c);
  for (int i = 64; i < 80; i++) assert(small[i] == 0x5A);
  assert(strlen(small) < 64);
  box2::state() = saved;
  box2::boot() = saved_boot;
}

// The echo core: a token out, the same token back on the same connection in time.
static void test_echo() {
  using R = box2::Echo::Result;
  box2::MqttLink link;
  box2::Echo e;
  char tok[box2::Echo::TOKEN_LEN + 1], old[box2::Echo::TOKEN_LEN + 1];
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
  // no connection at all
  e.begin(0, 1, 0, 15000, tok);
  e.heard(tok, 8);
  assert(e.poll(0, 0) == R::FAILED);
  printf("echo core ok\n");
}
// broker_confirms(): the wait around the core, with a fake broker.
static void test_broker_confirms() {
  box2::MqttLink &link = box2::mqtt_link();
  std::string sent;
  int sends = 0;
  // no sender yet, then no connection: false at once, nothing sent
  assert(!box2::broker_confirms(15000));
  box2::echo_sender() = [&](const char *t) { sends++; sent = t; box2::echo().heard(t, strlen(t)); return true; };
  link.down();
  assert(!box2::broker_confirms(15000) && sends == 0);
  link.up();
  int64_t t0 = g_now_us;
  assert(box2::broker_confirms(15000) && sends == 1 && g_now_us - t0 < 100000);
  // a wrong token, or none: false after 15 s
  box2::echo_sender() = [&](const char *) { box2::echo().heard("00000000", 8); return true; };
  t0 = g_now_us;
  assert(!box2::broker_confirms(15000));
  assert(g_now_us - t0 >= 15000000 && g_now_us - t0 < 15100000);
  // the token can't be sent: false at once
  box2::echo_sender() = [](const char *) { return false; };
  t0 = g_now_us;
  assert(!box2::broker_confirms(15000) && g_now_us == t0);
  // reconnected between the visit's publish and the echo
  box2::echo_sender() = [&](const char *t) { box2::echo().heard(t, strlen(t)); return true; };
  uint32_t before = link.id();
  link.down();
  link.up();
  assert(!box2::broker_confirms(15000, before));
  assert(box2::broker_confirms(15000, link.id()));
  box2::echo_sender() = nullptr;
  link.down();
  printf("broker_confirms ok\n");
}

// How long a wake waits for the network: from boot, or from the last visit.
static void test_ship_grace() {
  const uint32_t G = 60000;
  // The interval calls it once a second.
  auto run = [&](box2::ShipGrace &g, uint32_t from, uint32_t to, bool open, int pending) {
    bool over = false;
    for (uint32_t t = from; t != to; t += 1000) over = g.over(t, open, pending, G);
    return over;
  };
  // no broker, no visit: the grace from boot
  box2::ShipGrace idle;
  assert(!idle.over(59999, false, 0, G) && idle.over(60000, false, 0, G));
  // a long visit: the grace starts when its event closes, not at boot
  box2::ShipGrace lng;
  assert(!run(lng, 1000, 201000, true, 0));       // open for 200 s
  assert(!lng.over(201000, false, 1, G));         // closed and journaled
  assert(!run(lng, 202000, 261000, false, 1));    // 15 s wait + 30 s retry fit
  assert(lng.over(261000, false, 1, G));          // no broker: ends after the grace
  // several visits: each one starts it again; delivering one does not
  box2::ShipGrace many;
  run(many, 1000, 100000, true, 0);
  assert(!many.over(100000, false, 1, G));
  assert(!many.over(130000, false, 2, G));        // journaled between two ticks
  assert(!many.over(150000, false, 1, G));        // one delivered
  assert(!many.over(189999, false, 1, G) && many.over(190000, false, 1, G));
  // an event that closed without an entry counts too
  box2::ShipGrace lost;
  run(lost, 1000, 101000, true, 0);
  assert(!lost.over(101000, false, 0, G) && lost.over(160000, false, 0, G));
  // millis() wraps during the grace
  box2::ShipGrace wrap;
  const uint32_t close = 0xFFFFFFFFu - 10000;
  assert(!wrap.over(close, true, 0, G));
  assert(!wrap.over(close + 1000, false, 1, G));
  assert(!wrap.over(close + 60999, false, 1, G) && wrap.over(close + 61000, false, 1, G));
  printf("ship grace ok\n");
}

int main() {
  using box2::Mode;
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
  auto &s = box2::state();
  printf("after 40 idle checks: base %.1f, cold_off %.1f (learn_n %d), est_warm %.1f, checks %u\n",
         s.base_g, s.cold_off_g, s.learn_n, box2::boot().est_warm_g, s.st.checks);
  assert(wakes == 0 && std::fabs(s.cold_off_g - 15) < 0.5);
  // slow drift +10 g over 20 checks: no wake, est_warm follows
  for (int i = 1; i <= 20; i++) assert(run_boot(5015 + i * 0.5f) == Mode::CHECK);
  printf("after drift: base %.1f est_warm %.1f\n", s.base_g, box2::boot().est_warm_g);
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
  printf("cat: mode %s, wake reading %.0f, est_warm %.1f\n", box2::mode_str(m), box2::boot().wake_reading_g, box2::boot().est_warm_g);
  assert(m == Mode::VISIT);
  // firmware handles visit, goes to sleep with warm level +30 g pee (corrected)
  sleep_from_firmware(5010 + 30);
  assert(std::isnan(s.base_g));
  Mode m2 = run_boot(5040 + 7);
  printf("first check after visit: %s base %.1f (ref warm %.1f + cold %.1f)\n", box2::mode_str(m2), s.base_g, s.warm_g, s.cold_off_g);
  assert(m2 == Mode::CHECK);
  // lid lifted: -490 g
  assert(run_boot(5040 + 15 - 490) == Mode::VISIT);
  // heartbeat after an hour of idle
  sleep_from_firmware(4550);
  int hb = 0;
  for (int i = 0; i < 800 && !hb; i++) { if (run_boot(4550 + 15) == Mode::HEARTBEAT) hb = i + 1; }
  printf("heartbeat after %d checks (%.0f min)\n", hb, hb * 5 / 60.0);
  assert(hb > 640 && hb < 670);  // 64 checks before this stretch: 720 in all = 60 min
  char buf[256]; box2::summary(buf, sizeof buf); printf("%s\n", buf);
  test_stats_json();
  box2::log_ring(3);
  // HX711 missing: heartbeat (report), not maintenance
  g_dead = true; Mode md = run_boot(0); g_dead = false;
  assert(s.missing_mask == 0x0F);
  // a cell whose DOUT stays low after every read (shorted wire): times out too, no hang
  g_late_n = 1000; Mode ms = run_boot(4565); g_late_n = 0;
  printf("stuck-low cell: %s, missing mask 0x%X\n", box2::mode_str(ms), s.missing_mask);
  assert(ms == Mode::HEARTBEAT && s.missing_mask == 0x04);
  printf("dead HX711: %s, timeouts %u\n", box2::mode_str(md), s.st.timeouts);
  assert(md == Mode::HEARTBEAT);
  // warm-up correction share
  printf("share 0/5/20/45/60: %.2f %.2f %.2f %.2f %.2f\n", box2::warmup_share(0), box2::warmup_share(5), box2::warmup_share(20), box2::warmup_share(45), box2::warmup_share(60));
  // heartbeat interval from the setting in minutes, with the fallback
  assert(box2::heartbeat_s(720, 60) == 43200 && box2::heartbeat_s(NAN, 60) == 3600 && box2::heartbeat_s(1, 60) == 3600);
  test_echo();
  test_broker_confirms();
  test_ship_grace();
  printf("ALL OK\n");
}
