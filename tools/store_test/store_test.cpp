// Holding a visit until the box knows the time, and stepping past one that can't be sent.
// Run: sh tools/store_test/run.sh
#include <algorithm>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>

#include "visit_blob.h"
#include "visit_store.h"
#include "visit_time.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); } } while (0)

static const uint64_t DAY = 24ull * 3600 * 1000;
static const int64_t NOW = 1798500000;
// What visit_blob.h at 4b00892, before visits could be held, wrote for visit(42, 3) at NOW, with the cats' names added.
static const std::string GOLDEN = R"({"id":1798499958,"ended":1798500000,"clock_valid":true,"duration":42,"samples":3,"stored":3,"long_enough":false,"continued":false,"silent":false,"drops":[],"drops_overflow":false,"zones":[[0,0,1]],"visit":null,"box":{"kind":"none","level":0,"added":0,"box":0,"zero_valid":false,"zero":0,"absent":false,"scooped":false,"lid_off":false,"lid_delta":0,"lid_healed":false,"low_end":false,"recovered_g":0},"config":{"cat_weights":[0,0,0,0,0],"cats":["","","","",""],"sd_threshold":0,"tare":0,"auto_tare":0,"spike":0,"vibration":0,"activity_off":0,"timeout":0,"box":{"box_g":0,"off_tol":0,"empty_tol":0,"lift":0,"return_tol":0,"top_up_min":0,"scoop_min":0,"scoop_min_s":0,"settle_s":0,"lid_g":0,"lid_tol":30}},"calibration":{"coefficient":0,"tare":0,"at":null,"zero_drift":0},"fw":{"project":"p","version":"v","build":""}})";

/** A box: the journal in flash survives restart(), everything else doesn't. */
struct Box {
  std::unique_ptr<VisitStore> store;
  std::vector<std::string> sent, tried;
  bool online = true, was_sending = false;
  VisitClock clock{false, 0, 1000};
  std::set<int> refused;  // visits the broker never takes, by duration
  bool connected = true, connected_at_try = true;
  bool refusal_disconnects = false;
  // The client's copy of a failed visit spoils what is sent within 30 s of it.
  enum { NO_COPY, COPY_DISCONNECTS, COPY_FILLS_MEMORY } leftover = NO_COPY;
  uint64_t copy_until = 0;
  std::function<void()> during;                // while a visit is being sent
  std::function<void(int, bool)> after_try;    // its duration, and whether it was taken

  explicit Box(uint32_t sectors = 80) { flash() = FakeFlash(sectors); warnings().clear(); restart(); }
  void restart() {
    flash().left = -1;
    store = std::make_unique<VisitStore>();
    store->set_clock([this] { return clock; }, DAY);
    store->set_can_send([this] { return connected; });
    CHECK(store->setup("visits", [this](const char *d, size_t n) {
      tried.emplace_back(d, n);
      was_sending = store->sending();
      const int duration = duration_of(tried.back());
      connected_at_try = connected;
      if (during) during();
      CHECK(tried.back() == std::string(d, n));  // nobody wrote there meanwhile
      const bool spoiled = leftover != NO_COPY && clock.up_ms < copy_until;
      const bool ok = online && !refused.count(duration) && !spoiled;
      if (ok) sent.emplace_back(d, n);
      else if (refusal_disconnects || leftover == COPY_DISCONNECTS) connected = false;
      if (!ok && !(spoiled && leftover == COPY_FILLS_MEMORY)) copy_until = clock.up_ms + 30000;
      if (after_try) after_try(duration, ok);
      return ok;
    }));
  }
  static int duration_of(const std::string &frame);
  static std::vector<int> durations(const std::vector<std::string> &frames) {
    std::vector<int> out;
    for (auto &f : frames) out.push_back(duration_of(f));
    return out;
  }
  int tries(int duration) const {
    int n = 0;
    for (auto &f : tried) n += duration_of(f) == duration;
    return n;
  }
  /** What the shipping task does with nobody waking it: a round every 30 s. */
  void rounds(int n) {
    while (n-- > 0) {
      store->ship();
      pass(30000);
    }
  }
  void set_time(int64_t now) { clock.valid = true; clock.now_s = now; }
  void pass(uint64_t ms) { clock.up_ms += ms; clock.now_s += ms / 1000; }

  /** A visit that ends now. Without a clock it is held. */
  void visit(int duration, int samples = 20) {
    begin(samples);
    end(duration, samples);
  }
  static WeightBuffer &buffer() { static WeightBuffer b; return b; }
  void begin(int samples) {
    WeightBuffer &buf = buffer();
    std::vector<int16_t> codes(samples);
    for (int i = 0; i < samples; i++) codes[i] = static_cast<int16_t>(i * 7);
    ZoneEntry zone{0, 0.0f, SA_SCALE_ABS};
    buf.restore(codes.data(), samples, &zone, 1);
    CHECK(store->open([](uint32_t off, uint32_t *avail) { return buffer().frame_bytes(off, avail); }));
  }
  void end(int duration, int samples) {
    WeightBuffer &buf = buffer();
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
int Box::duration_of(const std::string &frame) { return static_cast<int>(num(trailer(frame), "duration")); }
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

using Order = std::vector<int>;
static const uint64_t HOUR = 3600 * 1000, MINUTE = 60 * 1000;

static void stuck_visit_steps_aside() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20, 30}) b.visit(d);
  b.refused = {10};
  const std::string before(flash().bytes.begin(), flash().bytes.begin() + VisitStore::SECTOR);
  b.rounds(3);
  CHECK(b.sent.empty() && b.durations(b.tried) == Order({10, 10, 10}) && b.store->pending() == 3);
  b.rounds(1);
  CHECK(b.durations(b.sent) == Order({20, 30}) && b.store->pending() == 1 && !b.store->sending());
  CHECK(before == std::string(flash().bytes.begin(), flash().bytes.begin() + VisitStore::SECTOR));
}
static void stuck_visit_is_tried_again() {
  Box b;
  b.set_time(NOW);
  b.clock.up_ms = (1ull << 32) - 5000;
  for (int d : {10, 20}) b.visit(d);
  b.refused = {10};
  b.rounds(4);
  CHECK(b.durations(b.sent) == Order({20}));
  b.refused.clear();
  b.pass(3 * MINUTE);  // 60 s of the 5 minutes went by in the rounds
  CHECK(b.tries(10) == 3);
  b.rounds(5);
  CHECK(b.durations(b.sent) == Order({20, 10}) && b.store->pending() == 0);
}
/** Kicked every 10 s for `minutes`: when that visit was tried, in minutes from now. */
static Order tries_within(Box &b, int duration, int minutes) {
  Order at;
  const uint64_t from = b.clock.up_ms;
  b.after_try = [&](int d, bool) { if (d == duration) at.push_back(int((b.clock.up_ms - from) / MINUTE)); };
  while (b.clock.up_ms - from < minutes * MINUTE) {
    b.pass(10000);
    b.store->ship();
  }
  b.after_try = nullptr;
  return at;
}
/** Only visit 10 is left, and it was set aside this moment. */
static void leave_one_set_aside(Box &b) {
  b.set_time(NOW);
  b.visit(10);
  b.refused = {10};
  b.rounds(2);
  b.store->ship();
  CHECK(b.tries(10) == 3);
}
static void retries_get_rarer() {
  Box b;
  leave_one_set_aside(b);
  CHECK(tries_within(b, 10, 200) == Order({5, 15, 35, 75, 135, 195}) && b.store->pending() == 1);
}
static void five_minutes_again() {
  for (bool taken : {true, false}) {
    Box b;
    leave_one_set_aside(b);
    CHECK(tries_within(b, 10, 35) == Order({5, 15, 35}));
    b.visit(20);
    if (!taken) b.refused.insert(20);
    // Taken at once: 5 minutes from the last failure. Set aside after 40 s: 5 minutes from that.
    const Order at = tries_within(b, 10, 25);
    CHECK(at == (taken ? Order({5, 15}) : Order({5, 16})));
    CHECK(b.tries(20) == (taken ? 1 : 7));  // 5 in the first 40 s, 2 passes
  }
}
/** One accepted in the middle of a pass doesn't begin another. */
static void acceptance_in_a_pass() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20, 30}) b.visit(d);
  b.online = false;
  b.rounds(8);
  b.store->ship();
  b.online = true;
  b.refused = {10, 30};
  b.tried.clear();
  CHECK(tries_within(b, 10, 14) == Order({5, 10}));
  CHECK(b.durations(b.tried) == Order({10, 20, 30, 10, 30}) && b.durations(b.sent) == Order({20}));
}
/** 10 never goes. Its copy must be gone before the next one gets its only try of the pass. */
static void leftover_copy() {
  for (auto kind : {Box::COPY_DISCONNECTS, Box::COPY_FILLS_MEMORY}) {
    Box b;
    b.set_time(NOW);
    for (int d : {10, 20, 30}) b.visit(d);
    b.online = false;
    b.rounds(9);
    CHECK(b.tries(30) == 3);
    b.online = true;
    b.refused = {10};
    b.leftover = kind;
    b.tried.clear();
    for (int s = 0; s < 10 * 60; s += 5) {  // back 5 s after each disconnection, and that kicks
      b.store->ship();
      b.pass(5000);
      b.connected = true;
    }
    CHECK(b.durations(b.sent) == Order({20, 30}) && b.tries(20) == 1 && b.tries(30) == 1);
    CHECK(b.tries(10) <= 2 && b.store->pending() == 1);
    // A new one goes at once.
    b.tried.clear();
    b.visit(40);
    b.copy_until = 0;
    b.store->ship();
    CHECK(b.duration_of(b.sent.back()) == 40 && b.tries(40) == 1);
  }
}
static void offline_is_no_failure() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20, 30}) b.visit(d);
  b.connected = false;
  b.rounds(100);
  CHECK(b.tried.empty() && b.store->pending() == 3 && !b.store->sending());
  b.connected = true;
  b.rounds(1);
  CHECK(b.durations(b.sent) == Order({10, 20, 30}) && b.store->pending() == 0);
}
static void all_fail() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20, 30}) b.visit(d);
  b.online = false;
  b.rounds(20);
  CHECK(b.sent.empty() && b.store->pending() == 3);
  for (int d : {10, 20, 30}) CHECK(b.tries(d) >= 3);
  b.online = true;
  b.rounds(20);
  // The last failure came in the middle of a pass: the rest of it goes first.
  CHECK(b.durations(b.sent) == Order({20, 30, 10}) && b.store->pending() == 0);
}
static void restart_forgets_it() {
  Box b;
  b.set_time(NOW);
  b.visit(10);
  b.refused = {10};
  b.rounds(4);
  b.online = false;
  b.visit(20);
  CHECK(b.tries(10) == 3);
  b.tried.clear();
  b.refused.clear();
  b.online = true;
  b.restart();
  b.rounds(1);
  CHECK(b.durations(b.tried) == Order({10, 20}) && b.store->pending() == 0);
}
static void held_visit_still_waits() {
  Box b;
  b.visit(10);
  b.clock.valid = true;
  b.clock.now_s = NOW;
  b.visit(20);
  b.clock.valid = false;
  b.rounds(100);
  CHECK(b.tried.empty() && b.store->pending() == 2 && b.store->held() == 1);
  b.set_time(NOW + 3000);
  b.rounds(1);
  CHECK(b.durations(b.sent) == Order({10, 20}));
}
/** The writer comes round to the stuck one's sectors; the visit written there owes nothing to it. */
static void full_journal_with_one_stuck() {
  Box b;
  b.set_time(NOW);
  b.visit(10);
  b.refused = {10};
  b.rounds(3);
  for (int d : {101, 102, 103, 104}) {
    b.visit(d, 36000);
    b.rounds(1);
    CHECK(b.sent.size() == size_t(d - 100) && b.duration_of(b.sent.back()) == d && b.store->pending() == 1);
  }
  CHECK(warnings().find("dropping") == std::string::npos);
  b.refused = {10, 105};
  b.visit(105, 36000);
  CHECK(warnings().find("Journal full: dropping undelivered visit seq 1\n") != std::string::npos);
  CHECK(b.store->pending() == 1);
  b.rounds(2);
  CHECK(b.tries(105) == 2);
  b.refused.clear();
  b.rounds(1);
  CHECK(b.durations(b.sent) == Order({101, 102, 103, 104, 105}) && b.store->pending() == 0);
}
/** Connecting, the time and a finished visit each wake the task: that is one round. */
static void tries_in_quick_succession_count_once() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20}) b.visit(d);
  b.refused = {10};
  for (int i = 0; i < 10; i++) {
    b.store->ship();
    b.pass(100);
  }
  b.refused.clear();
  b.store->ship();
  CHECK(b.durations(b.sent) == Order({10, 20}));
}
/** Refused by hanging up, and reconnected 5 s later: it neither blocks the others nor uses up their turn. */
static void refusal_that_ends_the_connection() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20, 30}) b.visit(d);
  b.refusal_disconnects = true;
  b.online = false;
  auto reconnects = [&](int n) {
    while (n-- > 0) {
      b.store->ship();
      b.pass(5000);
      b.connected = true;
    }
  };
  reconnects(60);
  for (int d : {10, 20, 30}) CHECK(b.tries(d) >= 3);
  CHECK(b.sent.empty() && b.store->pending() == 3);
  b.online = true;
  b.refused = {10};
  const int before = b.tries(10);
  b.pass(HOUR);
  reconnects(7);
  CHECK(b.tries(10) == before + 1 && b.sent.empty());
  reconnects(1);
  CHECK(b.tries(10) == before + 1 && b.durations(b.sent) == Order({20, 30}) && b.store->pending() == 1);
}
/** A new visit doesn't wait for those set aside, and they still get their turn. */
static void new_visit_goes_before_those_set_aside() {
  Box b;
  b.set_time(NOW);
  for (int d : {10, 20}) b.visit(d);
  b.online = false;
  b.rounds(7);
  b.online = true;
  b.visit(30);
  b.store->ship();
  CHECK(b.durations(b.sent) == Order({30}) && b.store->pending() == 2);
  b.rounds(121);
  CHECK(b.durations(b.sent) == Order({30, 10, 20}));
}
/** One pass for all, whenever each was set aside, and a failure in it only makes the others wait 35 s. */
static void those_set_aside_are_tried_together() {
  Box b;
  b.set_time(NOW);
  b.online = false;
  b.visit(10);
  b.rounds(3);
  b.pass(HOUR / 2);
  for (int d : {20, 30}) b.visit(d);
  b.rounds(6);
  b.online = true;
  b.refused = {10};
  b.pass(HOUR / 2);
  b.store->ship();
  b.pass(34000);
  b.store->ship();
  CHECK(b.tries(10) == 4 && b.sent.empty());
  b.pass(1000);
  b.store->ship();
  CHECK(b.tries(10) == 4 && b.durations(b.sent) == Order({20, 30}) && b.store->pending() == 1);
}
/** 10 in sector 0 and 20 in sector 1, both set aside, and the writer about to come round to them. */
static void writer_comes_round(Box &b) {
  b.set_time(NOW);
  for (int d : {10, 20}) b.visit(d);
  b.online = false;
  b.rounds(6);
  b.online = true;
  for (int d : {101, 102, 103, 104}) b.visit(d, 36000);
  b.store->ship();
  CHECK(b.durations(b.sent) == Order({101, 102, 103, 104}) && b.store->pending() == 2);
  CHECK(b.store->head_sector() + VisitStore::MAX_ENTRY > b.store->sectors());
  b.pass(HOUR);
}
static void visit_ends_while_another_is_sent() {
  for (bool taken : {true, false}) {
    Box b;
    writer_comes_round(b);
    // 20 goes first, so that only 10 is waiting where the writer comes round.
    b.refused = {10};
    b.rounds(3);
    CHECK(b.duration_of(b.sent.back()) == 20 && b.store->pending() == 1);
    b.pass(HOUR);
    if (taken) b.refused.clear();
    b.sent.clear();
    b.during = [&] {
      b.during = nullptr;
      CHECK(b.duration_of(b.tried.back()) == 10 && b.store->sending());
      for (int i = 0; i < 10; i++) b.store->step(0);
      b.visit(50, 9000);
      for (int i = 0; i < 10; i++) b.store->step(0);
    };
    b.store->ship();
    CHECK(b.durations(b.sent) == (taken ? Order({10, 50}) : Order({50})));
    CHECK(b.store->pending() == !taken && warnings().find("dropping") == std::string::npos);
    b.refused.clear();
    b.online = b.connected = true;
    b.pass(HOUR);
    b.rounds(3);
    CHECK(b.durations(b.sent) == (taken ? Order({10, 50}) : Order({50, 10})) && b.store->pending() == 0);
    b.restart();
    b.rounds(1);
    CHECK(b.sent.size() == 2);
  }
}
/** What the open visit may still grow into isn't sent: it would change on the way. */
static void nothing_is_sent_from_under_an_open_visit() {
  Box b;
  writer_comes_round(b);
  b.sent.clear();
  b.tried.clear();
  b.begin(9000);
  CHECK(b.store->pending() == 1);  // 10 had to make room, 20 is next
  b.during = [&] { b.store->drain(8 + 2 * 9000); };
  b.store->ship();
  CHECK(b.tried.empty());
  b.during = nullptr;
  b.store->discard();
  b.store->ship();
  CHECK(b.durations(b.sent) == Order({20}) && b.store->pending() == 0);
}
static void works_without_set_clock_and_set_can_send() {
  flash() = FakeFlash();
  { Box b; b.set_time(NOW); b.online = false; for (int d : {10, 20}) b.visit(d); }
  VisitStore store;
  Order tried;
  CHECK(store.setup("visits", [&](const char *d, size_t n) {
    tried.push_back(Box::duration_of(std::string(d, n)));
    return tried.back() != 10;
  }));
  for (int i = 0; i < 4; i++, fake_timer_us() += 30 * 1000000ll) store.ship();
  CHECK(tried == Order({10, 10, 10, 20}) && store.pending() == 1);
  fake_timer_us() += 300 * 1000000ll;
  store.ship();
  CHECK(tried.size() == 5 && tried.back() == 10);
}
/** Anything at once, against a plain list of what must still be there. */
static void random_days() {
  int dropped = 0, late = 0;
  const int failed_before = fails;
  for (uint32_t seed = 1; seed <= 100; seed++) {
    std::mt19937 rng(seed);
    auto chance = [&](int percent) { return int(rng() % 100) < percent; };
    Box b;
    b.set_time(NOW);
    struct Known {
      uint32_t seq; int samples; uint32_t sectors_before;
      bool held; uint64_t ended_ms;
      // As the rules have it, in whole seconds: failures, the last one counted, the last two tries.
      int fails = 0; uint64_t counted_s = 0, tried_s = 0, tried_before_s = 0;
      bool aside() const { return fails >= 3; }
    };
    std::map<int, Known> waiting;  // by duration, which also numbers the visits
    std::map<int, int> samples_of;
    uint32_t seq = 1, sectors = 0;
    size_t seen = 0;
    int next = 1;
    const bool big = seed % 2;
    uint64_t failed_s = 0;
    bool round_ended = false;
    int failed_in_a_row = 0;  // of those set aside, since one was taken or newly set aside
    /** Those that may go: none past one still waiting for its time. */
    auto can_go = [&] {
      std::vector<std::pair<int, Known *>> out;
      for (auto &w : waiting) {
        if (w.second.held) break;
        out.push_back({w.first, &w.second});
      }
      return out;
    };
    auto oldest = [&](bool aside) {
      for (auto &w : can_go()) if (w.second->aside() == aside) return w.first;
      return 0;
    };
    b.after_try = [&](int d, bool ok) {
      const uint64_t now = b.clock.up_ms / 1000;
      CHECK(b.connected_at_try && waiting.count(d));
      Known &v = waiting[d];
      if (!v.aside()) {
        CHECK(oldest(false) == d);
      } else {
        CHECK(oldest(false) == 0 && now - failed_s >= 35);
        for (auto &w : can_go()) CHECK(!w.second->aside() || w.second->tried_s >= v.tried_before_s);
      }
      if (ok) {
        for (auto &w : waiting) late += w.first < d;
        waiting.erase(d);
        failed_in_a_row = 0;
        return;
      }
      failed_s = now;
      if (v.aside()) {
        failed_in_a_row++;
        v.tried_before_s = v.tried_s;
      } else if (round_ended = true; v.fails == 0 || now - v.counted_s >= 20) {
        v.counted_s = now;
        if (++v.fails == 3) failed_in_a_row = 0;
      }
      v.tried_s = now;
    };
    auto ship = [&] {
      for (auto &w : waiting)
        if (b.clock.valid || b.clock.up_ms - w.second.ended_ms >= DAY) w.second.held = false;
      round_ended = false;
      b.store->ship();
      if (!b.connected || !b.online) return;
      // The link is good: what still waits is behind a failure that ended the round, or not due yet.
      if (oldest(false)) {
        CHECK(round_ended);
      } else if (oldest(true)) {
        CHECK(b.clock.up_ms / 1000 - failed_s < std::min(3600, 300 << std::min(failed_in_a_row, 4)));
      }
    };
    auto check = [&] {
      for (; seen < b.sent.size(); seen++) {
        const int d = b.duration_of(b.sent[seen]);
        uint32_t n;
        memcpy(&n, b.sent[seen].data() + 4, 4);
        CHECK(int(n) == samples_of[d] && trailer(b.sent[seen]).back() == '}');
      }
      CHECK(b.store->pending() == int(waiting.size()));
    };
    for (int step = 0; step < 400; step++) {
      const int what = rng() % 100;
      if (what < 25) {
        const int samples = big && chance(20) ? 36000 : 3 + rng() % 4000;
        warnings().clear();
        const uint32_t before = sectors;
        b.visit(next, samples);
        sectors += (2 * samples + 1300 + VisitStore::SECTOR - 1) / VisitStore::SECTOR;  // 1300: header and trailer
        for (auto it = waiting.begin(); it != waiting.end();) {
          const std::string line = "dropping undelivered visit seq " + std::to_string(it->second.seq) + "\n";
          if (warnings().find(line) == std::string::npos) { ++it; continue; }
          // Only once the writer has come round: all sectors, less what a wrap skips.
          CHECK(sectors - it->second.sectors_before >= 80 - VisitStore::MAX_ENTRY);
          it = waiting.erase(it);
          dropped++;
        }
        waiting[next] = {seq++, samples, before, !b.clock.valid, b.clock.up_ms};
        samples_of[next] = samples;
        if (chance(15)) b.refused.insert(next);
        next++;
      } else if (what < 80) {
        ship();
      } else if (what < 86) {
        b.connected = !b.connected;
      } else if (what < 91) {
        b.online = !b.online;
      } else if (what < 94) {
        b.refused.clear();
      } else if (what < 96) {
        b.clock.valid = !b.clock.valid;
      } else if (what < 98) {
        b.clock.up_ms = 1000;
        b.restart();
        failed_s = failed_in_a_row = 0;
        for (auto &w : waiting) w.second = {w.second.seq, w.second.samples, w.second.sectors_before, false, 0};
      }
      b.refusal_disconnects = chance(30);
      b.pass(chance(5) ? HOUR : rng() % 60000);
      check();
    }
    // Everything works again: all of it is there within the hour.
    b.clock.valid = b.online = b.connected = true;
    b.refusal_disconnects = false;
    b.refused.clear();
    for (int i = 0; i < 125; i++) {
      ship();
      b.pass(30000);
    }
    check();
    CHECK(waiting.empty() && b.store->pending() == 0);
    b.sent.clear();
    seen = 0;
    b.after_try = nullptr;
    b.restart();
    b.rounds(1);
    CHECK(b.sent.empty() && b.store->pending() == 0);
    if (fails != failed_before) { printf("seed %u\n", seed); return; }
  }
  CHECK(dropped > 0 && late > 0);  // or it tried nothing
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
  stuck_visit_steps_aside();
  stuck_visit_is_tried_again();
  retries_get_rarer();
  five_minutes_again();
  acceptance_in_a_pass();
  leftover_copy();
  offline_is_no_failure();
  all_fail();
  restart_forgets_it();
  held_visit_still_waits();
  full_journal_with_one_stuck();
  tries_in_quick_succession_count_once();
  refusal_that_ends_the_connection();
  new_visit_goes_before_those_set_aside();
  those_set_aside_are_tried_together();
  visit_ends_while_another_is_sent();
  nothing_is_sent_from_under_an_open_visit();
  works_without_set_clock_and_set_can_send();
  random_days();
  if (fails) return printf("%d FAILED\n", fails), 1;
  puts("ALL OK");
}
