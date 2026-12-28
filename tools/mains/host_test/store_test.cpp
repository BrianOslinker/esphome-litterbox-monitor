// Holding a visit until the box knows the time. Run: see README.md beside this file.
#include <memory>
#include <string>

#include "visit_blob.h"
#include "visit_store.h"
#include "visit_time.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); } } while (0)

static const uint64_t DAY = 24ull * 3600 * 1000;
static const int64_t NOW = 1798500000;
// What visit_blob.h at 4b00892, before visits could be held, wrote for visit(42, 3) at NOW.
static const std::string GOLDEN = R"({"id":1798499958,"ended":1798500000,"clock_valid":true,"duration":42,"samples":3,"stored":3,"long_enough":false,"continued":false,"silent":false,"drops":[],"drops_overflow":false,"zones":[[0,0,1]],"visit":null,"box":{"kind":"none","level":0,"added":0,"box":0,"zero_valid":false,"zero":0,"absent":false,"scooped":false,"lid_off":false,"lid_delta":0,"lid_healed":false,"low_end":false,"recovered_g":0},"config":{"cat_weights":[0,0,0,0,0],"sd_threshold":0,"tare":0,"auto_tare":0,"spike":0,"vibration":0,"activity_off":0,"timeout":0,"box":{"box_g":0,"off_tol":0,"empty_tol":0,"lift":0,"return_tol":0,"top_up_min":0,"scoop_min":0,"scoop_min_s":0,"settle_s":0,"lid_g":0,"lid_tol":30}},"fw":{"project":"p","version":"v"}})";

/** A box: the journal in flash survives restart(), everything else doesn't. */
struct Box {
  std::unique_ptr<VisitStore> store;
  std::vector<std::string> sent, tried;
  bool online = true, was_sending = false;
  VisitClock clock{false, 0, 1000};

  explicit Box(uint32_t sectors = 80) { flash() = FakeFlash(sectors); restart(); }
  void restart() {
    flash().left = -1;
    store = std::make_unique<VisitStore>();
    store->set_clock([this] { return clock; }, DAY);
    CHECK(store->setup("visits", [this](const char *d, size_t n) {
      tried.emplace_back(d, n);
      was_sending = store->sending();
      if (online) sent.emplace_back(d, n);
      return online;
    }));
  }
  void set_time(int64_t now) { clock.valid = true; clock.now_s = now; }
  void pass(uint64_t ms) { clock.up_ms += ms; clock.now_s += ms / 1000; }

  /** A visit that ends now. Without a clock it is held. */
  void visit(int duration, int samples = 20) {
    static WeightBuffer buf;
    std::vector<int16_t> codes(samples);
    for (int i = 0; i < samples; i++) codes[i] = static_cast<int16_t>(i * 7);
    ZoneEntry zone{0, 0.0f, SA_SCALE_ABS};
    buf.restore(codes.data(), samples, &zone, 1);
    CHECK(store->open([](uint32_t off, uint32_t *avail) { return buf.frame_bytes(off, avail); }));
    CHECK(store->drain(8 + 2 * samples));
    BoxEvent box{};
    BlobConfig cfg{};
    BlobEnd e{};
    e.clock_valid = clock.valid;
    e.ended = clock.valid ? clock.now_s : 0;
    e.id = clock.valid ? clock.now_s - duration : 0;
    e.hold = !clock.valid;
    e.duration_s = duration;
    e.samples = samples;
    e.box = &box;
    e.project = "p";
    e.version = "v";
    VisitRecorder rec;
    rec.begin(e.id);
    CHECK(rec.write_trailer(buf, e, cfg, [this](const char *d, size_t n) { return store->append(d, n); }) > 0);
    uint8_t h[8];
    VisitRecorder::header(h, samples);
    HeldVisit held{VisitRecorder::time_gap(samples), clock.up_ms, duration};
    CHECK(store->close(h, e.hold ? &held : nullptr));
  }
};

static std::string trailer(const std::string &frame) {
  uint32_t n;
  memcpy(&n, frame.data() + 4, 4);
  return frame.substr(8 + 2 * n);
}
/** The number after `"key":`, looked for once. */
static long long num(const std::string &json, const std::string &key) {
  const std::string k = "\"" + key + "\":";
  size_t p = json.find(k);
  if (p == std::string::npos || json.find(k, p + 1) != std::string::npos) return -999;
  return atoll(json.c_str() + p + k.size());
}
static bool dated(const std::string &j) { return j.find("{\"clock_valid\":true,") == 0; }
static bool given_up(const std::string &j) {
  size_t p = strlen("{\"clock_valid\":");
  while (p < j.size() && j[p] == ' ') p++;
  return j.compare(p, 6, "false,") == 0 && num(j, "id") == 0 && num(j, "ended") == 0;
}
/** The head of the trailer, field by field, as a strict JSON reader takes it. */
static bool head_reads(const std::string &j) {
  size_t p = 0;
  auto ws = [&] { while (p < j.size() && j[p] == ' ') p++; };
  auto lit = [&](const char *s) { ws(); size_t n = strlen(s); bool ok = j.compare(p, n, s) == 0; p += n; return ok; };
  auto digits = [&] { ws(); size_t s = p; while (p < j.size() && isdigit(j[p])) p++; return p > s && (p == s + 1 || j[s] != '0'); };
  if (!lit("{\"clock_valid\":")) return false;
  ws();
  if (!lit(j[p] == 't' ? "true" : "false")) return false;
  return lit(",") && lit("\"id\":") && digits() && lit(",") && lit("\"ended\":") && digits() && lit(",") &&
         lit("\"duration\":") && digits() && lit(",") && lit("\"samples\":");
}

static void clock_set_gives_todays_bytes() {
  Box b;
  b.set_time(NOW);
  b.visit(42, 3);
  b.store->ship();
  CHECK(b.sent.size() == 1);
  CHECK(trailer(b.sent[0]) == GOLDEN);
}
static void held_then_dated() {
  Box b;
  b.visit(42);
  b.store->ship();
  CHECK(b.sent.empty() && b.store->pending() == 1 && b.store->held() == 1);
  b.pass(5400 * 1000);
  b.set_time(NOW);
  b.store->ship();
  CHECK(b.sent.size() == 1 && b.store->pending() == 0 && b.store->held() == 0);
  CHECK(b.was_sending && !b.store->sending());
  std::string j = trailer(b.sent.at(0));
  CHECK(dated(j) && head_reads(j));
  CHECK(num(j, "ended") == NOW - 5400 && num(j, "id") == NOW - 5400 - 42 && num(j, "duration") == 42);
}
static void fields_can_become_spaces() {
  for (int64_t t : {int64_t(0), NOW, INT64_MAX}) {
    for (bool valid : {true, false}) {
      char f[VISIT_TIME_FIELD];
      visit_time_field(f, t, t, valid);
      std::string s(f, sizeof(f));
      CHECK(s.find("\"ended\":" + std::to_string(valid ? t : 0) + ",") != std::string::npos);
      for (char c : s) CHECK((c & 0x20) && !(c & 0x80));
    }
  }
}
static void later_visits_wait_in_order() {
  Box b;
  b.visit(10);
  b.set_time(NOW);
  b.clock.valid = true;
  b.online = false;
  b.visit(20);
  b.visit(30);
  b.online = true;
  b.store->ship();
  CHECK(b.sent.size() == 3);
  for (int i = 0; i < 3; i++) CHECK(num(trailer(b.sent.at(i)), "duration") == 10 * (i + 1));
}
static void a_dated_visit_waits_behind_a_held_one() {
  Box b;
  b.visit(10);
  b.clock = {true, NOW, 2000};
  b.visit(20);
  b.clock.valid = false;
  b.store->ship();
  CHECK(b.sent.empty() && b.store->pending() == 2);
}
/** The shipper can have read the clock just before the visit ended. */
static void ended_after_the_clock_was_read() {
  for (bool valid : {false, true}) {
    Box b;
    b.clock.up_ms = 5000;
    b.visit(10);
    b.clock = {valid, NOW, 4999};
    b.store->ship();
    CHECK(b.sent.empty() && b.store->held() == 1);
    b.clock = {true, NOW, 5000};
    b.store->ship();
    CHECK(b.sent.size() == 1 && dated(trailer(b.sent.at(0))) && num(trailer(b.sent.at(0)), "ended") == NOW);
  }
}
/** Wi-Fi's own restart is the only way out if Wi-Fi itself is stuck. */
static void restart_is_held_off_for_a_day_offline() {
  const uint64_t H = 3600 * 1000;
  RestartHold r(DAY);
  CHECK(!r.needed(true, false, 0, H) && r.needed(true, false, 1, 2 * H));
  for (uint64_t t = 3; t < 26; t++) CHECK(r.needed(false, false, 1, t * H));
  for (uint64_t t = 26; t < 240; t++) CHECK(!r.needed(false, false, 1 + t / 6, t * H));  // more visits don't extend it
  CHECK(r.needed(false, true, 0, 240 * H));  // a visit is always finished first
  CHECK(r.needed(true, false, 1, 241 * H) && r.needed(false, false, 1, 242 * H));
}
static void two_given_up_after_a_day() {
  Box b;
  b.visit(10);
  b.visit(20);
  b.pass(DAY);
  b.online = false;
  b.store->ship();
  CHECK(b.store->held() == 0 && b.store->pending() == 2);
  b.online = true;
  b.store->ship();
  CHECK(b.sent.size() == 2);
  for (auto &f : b.sent) CHECK(given_up(trailer(f)) && head_reads(trailer(f)));
}
static void both_dated_though_sending_fails() {
  Box b;
  b.visit(10);
  b.pass(60000);
  b.visit(20);
  b.set_time(NOW);
  b.online = false;
  b.store->ship();
  b.clock = {false, 0, 1000};
  b.online = true;
  b.restart();
  b.store->ship();
  CHECK(b.sent.size() == 2);
  CHECK(num(trailer(b.sent.at(0)), "ended") == NOW - 60 && num(trailer(b.sent.at(1)), "ended") == NOW);
}
static void given_up_at_a_day_not_before() {
  Box b;
  b.clock.up_ms = (1ull << 32) - 5000;
  b.visit(10);
  b.pass(DAY - 1000);
  b.store->ship();
  CHECK(b.sent.empty() && b.store->held() == 1);
  b.pass(1000);
  b.store->ship();
  CHECK(b.sent.size() == 1 && given_up(trailer(b.sent.at(0))));
}
static void restart_while_held() {
  for (bool clock_set : {false, true}) {
    Box b;
    b.visit(10);
    b.clock = {clock_set, NOW, 1000};
    b.restart();
    b.store->ship();
    b.store->ship();
    CHECK(b.sent.size() == 1 && given_up(trailer(b.sent.at(0))) && head_reads(trailer(b.sent.at(0))));
  }
}
/** The decision stands once writing has begun, whatever the clock does next. */
static void clock_changes_between_tries() {
  Box b;
  b.visit(42);
  b.set_time(NOW);
  b.online = false;
  b.store->ship();
  b.set_time(NOW + 86399);
  b.online = true;
  b.store->ship();
  CHECK(b.sent.size() == 1 && b.tried.size() == 2 && b.tried[0] == b.tried[1]);
  CHECK(num(trailer(b.sent.at(0)), "ended") == NOW);
}
static void clock_changes_after_a_failed_write() {
  for (long good = 0; good <= 140; good++) {
    Box b;
    b.visit(42);
    b.set_time(NOW);
    flash().good = good;
    b.store->ship();
    flash().good = -1;
    b.set_time(NOW + 86399);
    b.store->ship();
    CHECK(b.sent.size() == 1 && head_reads(trailer(b.sent.at(0))));
    CHECK(num(trailer(b.sent.at(0)), "ended") == NOW);
  }
}
static void power_cuts() {
  for (bool dating : {true, false}) {
    // How many bytes settling writes, to cut after each of them.
    auto prepare = [&](Box &b) {
      b.visit(42);
      b.online = false;
      if (dating) b.set_time(NOW); else b.pass(DAY);
      flash().written = 0;
    };
    long total, repaired = 0;
    { Box b; prepare(b); b.store->ship(); total = flash().written; }
    CHECK(total >= 128);
    for (long first = 0; first <= total; first++) {
      for (long second = 0; second <= 140; second++) {
        Box b;
        prepare(b);
        flash().left = first;
        try { b.store->ship(); } catch (const PowerCut &) {}
        b.clock = {true, NOW + 777, 1000};
        b.restart();
        flash().left = second;
        try { b.store->ship(); } catch (const PowerCut &) {}
        b.restart();
        b.online = true;
        b.store->ship();
        CHECK(b.sent.size() == 1);
        if (b.sent.size() != 1) return;
        std::string j = trailer(b.sent[0]);
        bool right = dated(j) && num(j, "ended") == NOW && num(j, "id") == NOW - 42;
        CHECK(head_reads(j) && (given_up(j) || (dating && right)));
        repaired += right;
      }
    }
    CHECK(dating == (repaired > 0));
  }
}
static void full_journal_drops_the_held_one() {
  Box b;
  b.visit(5);
  b.online = false;
  for (int i = 0; i < 12; i++) b.visit(100 + i, 36000);
  CHECK(b.store->held() < 13 && b.store->pending() < 13);
  CHECK(b.store->held() == b.store->pending());
  b.set_time(NOW);
  b.online = true;
  b.store->ship();
  CHECK(!b.sent.empty() && b.store->pending() == 0 && b.store->held() == 0);
  for (auto &f : b.sent) CHECK(dated(trailer(f)) && num(trailer(f), "duration") >= 100);
  CHECK(num(trailer(b.sent.back()), "duration") == 111);
}
/** More held than there is room to remember: the newest go out undated, none is lost. */
static void more_held_than_rows() {
  Box b(256);
  for (int i = 0; i < 70; i++) b.visit(i + 1);
  b.set_time(NOW);
  b.store->ship();
  CHECK(b.sent.size() == 70 && b.store->held() == 0);
  CHECK(dated(trailer(b.sent.at(0))) && given_up(trailer(b.sent.at(69))));
}
static void entry_from_before_the_update() {
  Box b;
  b.set_time(NOW);
  b.online = false;
  b.visit(42, 3);
  // Both spare words were left unwritten by the firmware before this one.
  VisitStore::Header h;
  memcpy(&h, flash().bytes.data(), sizeof(h));
  CHECK(h.magic == VisitStore::MAGIC && h.pad[0] == 0xFFFFFFFFu && h.pad[1] == 0xFFFFFFFFu);
  b.restart();
  b.online = true;
  b.store->ship();
  CHECK(b.sent.size() == 1 && trailer(b.sent.at(0)) == GOLDEN);
}

int main() {
  clock_set_gives_todays_bytes();
  held_then_dated();
  fields_can_become_spaces();
  later_visits_wait_in_order();
  a_dated_visit_waits_behind_a_held_one();
  ended_after_the_clock_was_read();
  restart_is_held_off_for_a_day_offline();
  two_given_up_after_a_day();
  both_dated_though_sending_fails();
  given_up_at_a_day_not_before();
  restart_while_held();
  clock_changes_between_tries();
  clock_changes_after_a_failed_write();
  power_cuts();
  full_journal_drops_the_held_one();
  more_held_than_rows();
  entry_from_before_the_update();
  if (fails) return printf("%d FAILED\n", fails), 1;
  puts("ALL OK");
}
