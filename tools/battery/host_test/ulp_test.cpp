// The idle check on the ULP (battery_ulp_logic.h, battery_ulp.h) on the Mac: against
// the main CPU's own check in battery_power.h on many random sequences, and
// through whole sleeps with the pins, chips and clocks of ulp_sim.h.
#define BATTERY_ULP_WITH_CHECK
#include "battery_power.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <vector>

using battery::Mode;

battery_ulp_shared_t g_battery_ulp;
uint32_t g_battery_ulp_sck;
const uint8_t BATTERY_ULP_BIN[4] = {};
const size_t BATTERY_ULP_BIN_LEN = 4;

esp_err_t ulp_riscv_load_binary(const uint8_t *, size_t) {
  assert(!g.ulp_timer);  // never under a running program
  assert(g.ns - g.ulp_reset_ns >= 20000);  // as Espressif's test waits after a reset
  memset((void *) &g_battery_ulp, 0, sizeof g_battery_ulp);
  g.ulp_loaded = true;
  return ESP_OK;
}

// ---------------------------------------------------------------- the ULP's hardware

static void ulp_spend(int64_t ns) {
  g.ns += ns;
  if (g.ns >= g.cut_ns) throw Cut{};
}
static uint64_t battery_ulp_hal_ticks(void) { ulp_spend(600); return rtc_time_get(); }
static uint32_t battery_ulp_hal_inputs(void) {
  ulp_spend(400);
  // Waiting for a conversion: don't simulate every look.
  int64_t next = INT64_MAX;
  bool idle = true;
  for (int c = 0; c < 4; c++) {
    if (g_chip[c].bit >= 0) idle = false;
    if (g_chip[c].ready_at > g.ns) next = std::min(next, g_chip[c].ready_at);
  }
  if (idle && !g_off && (next != INT64_MAX || g.dead))
    ulp_spend(std::min<int64_t>(200000, std::max<int64_t>(0, (next == INT64_MAX ? g.ns + 200000 : next) - g.ns)));
  uint32_t in = 0;
  for (int c = 0; c < 4; c++) {
    assert(g_pad[DOUT[c]].rtc_mux && !g_pad[DOUT[c]].rtc_en);
    if (dout(c)) in |= 1u << DOUT[c];
  }
  return in;
}
static void battery_ulp_hal_sck(int level) {
  ulp_spend(400);
  assert(g_battery_ulp_sck == 1u << (SCK + 10));
  rtc_gpio_set_level(SCK, level);
}
static bool battery_ulp_hal_main_asleep(void) { return g.ns < g.main_awake_from; }
static int g_lose_wakes;
static void battery_ulp_hal_wake_main(void) {
  if (g_lose_wakes > 0) { g_lose_wakes--; return; }
  g.wake_asked = true;
}
static void battery_ulp_hal_timer_stop(void) { g.ulp_timer = false; }

// ---------------------------------------------------------------- the main CPU

static float g_coef = 20000, g_tare = 100000;
static double g_to_counts(double grams) { return g_tare + grams / 1000 * g_coef; }
static int64_t g_boot_ns = 150000000;  // from the wake to our code
static std::function<void()> g_after_run;

static battery::Settings settings(uint32_t interval_ms = 2000) {
  battery::Settings set{g_tare, g_coef, interval_ms, 100, 3600, 0, true, true, {}};
  for (int c = 0; c < 4; c++) set.trim[c] = g_trim[c];
  return set;
}

static Mode start(int cause) {
  g.sleeping = false;
  g.cause = cause;
  g.boot_ns = g.ns - 1000000;
  battery::boot() = battery::Boot{};
  if (setjmp(g.slept)) { g.sleeping = true; return Mode::CHECK; }
  return battery::early_check({{DOUT[0], DOUT[1], DOUT[2], DOUT[3]}, SCK, RATE, 0});
}

static void fall_asleep(float warm_g, const battery::Settings &set) {
  gpio_set_level(RATE, 0);
  battery::before_sleep(set, warm_g);
  if (setjmp(g.slept)) { g.sleeping = true; return; }
  battery::enter_sleep(set.interval_ms);
}

/** From falling asleep to our code running again; returns the cause. */
static int sleep_through(int64_t button_ns = INT64_MAX) {
  assert(g.sleeping);
  deep_sleep_pads();
  assert(g_pad[SCK].level == 1);
  const int64_t timer_ns = g.ns + (int64_t) g.timer_us * 1000;
  int cause = button_ns < timer_ns ? ESP_SLEEP_WAKEUP_EXT1 : ESP_SLEEP_WAKEUP_TIMER;
  g.main_awake_from = std::min(timer_ns, button_ns);
  g.cut_ns = g.main_awake_from + g_boot_ns;
  g.wake_asked = false;
  int64_t next = g.ns + g.ulp_period_us * 1000LL;
  try {
    while (g.ulp_timer && !g.ulp_dead && !g.ulp_stuck && next < g.cut_ns) {
      g.ns = next;
      battery_ulp_run(&g_battery_ulp);
      if (g_after_run) g_after_run();
      next = g.ns + g.ulp_period_us * 1000LL;
      if (g.wake_asked && g.ns < g.main_awake_from) {
        assert(g.ulp_wakes);
        cause = ESP_SLEEP_WAKEUP_ULP;
        g.main_awake_from = g.ns;
        g.cut_ns = g.ns + g_boot_ns;
      } else if (g.ns < g.main_awake_from) {
        // Off between checks, unless it is waiting to be heard.
        assert(g_pad[SCK].level == (g_battery_ulp.live[g_battery_ulp.cur].wake ? 0 : 1));
      }
    }
  } catch (Cut &) {
  }
  g.ns = std::max(g.ns, g.main_awake_from + g_boot_ns);
  g.cut_ns = INT64_MAX;
  return cause;
}

/** Sleeps, wakes and starts until the main CPU stays up. */
static Mode run_until_up(int *starts = nullptr) {
  for (;;) {
    const int cause = sleep_through();
    if (starts) ++*starts;
    const Mode m = start(cause);
    if (!g.sleeping) return m;
  }
}

static void reset_world(bool sps80, bool ulp) {
  g = Sim{};
  g.sps80 = sps80;
  for (Pad &p : g_pad) p = Pad{};
  g_pad[SCK].level = 0;
  for (Chip &c : g_chip) c = Chip{};
  g_off = true;
  g_sck_since = 0;
  g_max_high_ns = 0;
  g_min_high_ns = g_min_low_ns = INT64_MAX;
  memset((void *) &battery::state(), 0, sizeof(battery::State));
  g.counts = [](int, int) { return g_to_counts(5000); };
  g_boot_ns = 150000000;
  g_after_run = nullptr;
  battery::sleep_watchdog() = nullptr;
  g.ns = 5000000000;
  assert(start(ESP_SLEEP_WAKEUP_UNDEFINED) == Mode::MAINTENANCE && !g.sleeping);
  battery::state().ulp.failed = ulp ? 0 : 255;  // 255: the main CPU checks, as without the ULP
}

// ---------------------------------------------------------------- the same decisions

/** The ULP has the pins: for a scale that only the ULP misreads. */
static bool ulp_reads() { return g_pad[SCK].rtc_mux; }

struct Seen {
  int outcome;
  double base, delta, learn_sum;
  int learn_n, faults, told, missing, step;
  uint32_t timeouts, late, false_wakes;
};

struct Script {
  // Per check: grams for each conversion, cells that don't answer, reads that end late.
  struct Check { double w[5]; uint8_t dead; uint8_t late; };
  std::vector<Check> checks;
  float warm, wake_g;
  uint32_t interval;
};

static Script make_script(std::mt19937 &rng, bool sps80) {
  std::normal_distribution<double> n01;
  std::uniform_real_distribution<double> u(0, 1);
  Script s;
  s.warm = (float) (3000 + 4000 * u(rng));
  s.wake_g = (float) (30 + 5 * (int) (u(rng) * 40));
  s.interval = 1000u << (int) (u(rng) * 3);
  const double noise = 0.3 + 2 * u(rng), offset = 25 * u(rng) - 5, drift = 0.3 * n01(rng);
  double level = s.warm;
  int fault = 0;
  uint8_t dead = 0;
  double broken = 0;
  for (int i = 0; i < 160; i++) {
    Script::Check c{};
    level += drift;
    if (u(rng) < 0.01) level += (u(rng) < 0.5 ? -1 : 1) * 110 * u(rng);  // scooped, nudged
    if (i > 100 && u(rng) < 0.01) level += 3000 * u(rng) + 200;  // a cat
    if (fault == 0 && u(rng) < 0.01) {
      fault = 1 + (int) (8 * u(rng));
      dead = u(rng) < 0.5 ? 1 + (int) (15 * u(rng)) : 0;
      broken = dead ? 0 : (u(rng) < 0.5 ? 60000 : -45000);
    }
    const double cold = offset * (1 - std::exp(-i * (double) s.interval / 30000.0));
    for (double &w : c.w) w = level + cold + noise * n01(rng) + (fault ? broken : 0);
    if (fault) c.dead = dead, fault--;
    if (u(rng) < 0.03) c.w[(int) (5 * u(rng))] += (u(rng) < 0.5 ? -1 : 1) * 40000 * u(rng);  // a glitch
    if (u(rng) < 0.05) c.late = (uint8_t) (1 + 7 * u(rng));
    s.checks.push_back(c);
  }
  (void) sps80;
  return s;
}

static std::vector<Seen> play(const Script &sc, bool sps80, bool ulp) {
  reset_world(sps80, ulp);
  g_boot_ns = 0;  // so that both check at the same times
  g.late_stays = false;
  int first = 0;
  auto at = [&](int n) -> const Script::Check * {
    const int i = n - first;
    return i >= 0 && i < (int) sc.checks.size() ? &sc.checks[i] : nullptr;
  };
  g.counts = [&](int n, int k) { auto *c = at(n); return g_to_counts(c ? c->w[k < 5 ? k : 4] : sc.warm); };
  // Compared here are the ULP's own decisions: the main CPU's second look finds no
  // reading, and believes them.
  g.dead = [&](int n, int cell) {
    if (ulp && !ulp_reads()) return true;
    auto *c = at(n);
    return c && (c->dead >> cell & 1);
  };
  g.late = [&](int n, int read) { auto *c = at(n); return c && read <= 3 && (c->late >> (read - 1) & 1); };
  battery::Settings set = settings(sc.interval);
  set.wake_g = sc.wake_g;
  set.sps80 = sps80;
  fall_asleep(sc.warm, set);
  first = g.powerups + 1;
  battery::State &s = battery::state();
  std::vector<Seen> seen;
  auto note = [&](const battery::Timing &t) {
    seen.push_back({t.outcome, s.base_g, t.delta_g, s.learn_sum, s.learn_n, s.faults_in_row, s.fault_told,
                    s.missing_mask, s.step_n, s.st.timeouts, s.st.late_reads, s.st.false_wakes});
  };
  // One check at a time: read the ULP's memory after each, as collect() would.
  // Its counters start again with every sleep.
  uint32_t known = 0;
  battery::Stats base{};
  if (ulp)
    g_after_run = [&] {
      const battery_ulp_live_t &l = g_battery_ulp.live[g_battery_ulp.cur];
      if (l.checks == known) return;
      known = l.checks;
      const battery_ulp_timing_t &t = g_battery_ulp.ring[(l.checks - 1) % BATTERY_ULP_RING];
      seen.push_back({(int) t.outcome, l.has_base ? battery::ulp::q_to_g(set, l.base) : NAN,
                      battery::ulp::q_to_diff_g(set, t.delta), battery::ulp::q_to_diff_g(set, l.learn_sum), l.learn_n,
                      l.faults_in_row, l.fault_told, l.missing, set.cal_coef < 0 ? -l.step_n : l.step_n, base.timeouts + l.timeouts,
                      base.late_reads + l.late_reads, base.false_wakes + l.false_wakes});
    };
  for (;;) {
    const int cause = sleep_through();
    const size_t before = s.st.checks;
    const Mode m = start(cause);
    if (!ulp && s.st.checks != before) note(s.ring[(s.ring_head + battery::RING - 1) % battery::RING]);
    if (!g.sleeping) {
      if (m == Mode::VISIT) break;
      // A fault, reported: keep what the checks know, and go on as after that wake.
      assert(m == Mode::HEARTBEAT);
      battery::boot().mode = Mode::VISIT;  // before_sleep() must not touch the heartbeat
      fall_asleep(NAN, set);
      base = s.st;
      known = 0;
    }
    if ((int) seen.size() >= (int) sc.checks.size() - 1) break;
  }
  g_after_run = nullptr;
  assert(g_max_high_ns < 60000 && g_min_high_ns >= 200 && g_min_low_ns >= 200);
  // The ULP makes many checks per sleep of the main CPU, and runs on past the script.
  if (seen.size() > sc.checks.size() - 1) seen.resize(sc.checks.size() - 1);
  return seen;
}

static void test_same_decisions() {
  std::mt19937 rng(20261223);
  int checks = 0, steps = 0, visits = 0, faults = 0, falses = 0, lates = 0, learned = 0, near = 0, shifted = 0;
  double worst_base = 0, worst_delta = 0;
  const int N = 1500;
  for (int i = 0; i < N; i++) {
    const bool sps80 = i & 1;
    g_coef = (i & 2 ? -1 : 1) * (float) (i % 5 == 0 ? 8000 : i % 5 == 1 ? 420000 : 60000 + 100 * (i % 300));
    g_tare = (float) ((i % 7 - 3) * 200000);
    const Script sc = make_script(rng, sps80);
    const auto a = play(sc, sps80, false), b = play(sc, sps80, true);
    const size_t n = std::min(a.size(), b.size());
    bool stop = false;
    for (size_t k = 0; k < n && !stop; k++) {
      const Seen &x = a[k], &y = b[k];
      const bool same = x.outcome == y.outcome && x.learn_n == y.learn_n && x.faults == y.faults && x.told == y.told &&
                        x.timeouts == y.timeouts && x.late == y.late && x.false_wakes == y.false_wakes &&
                        x.missing == y.missing && x.step == y.step;
      if (!same) {
        // A reading within a hair of a limit may fall on either side of it, and
        // learning may begin a check apart: the main CPU adds up milliseconds.
        const double d = std::fabs(x.delta);
        if (std::fabs(d - sc.wake_g) < 0.05 || std::fabs(d - battery::TRACK_G) < 0.05) near++;
        else if (std::abs(x.learn_n - y.learn_n) == 1 && x.outcome == y.outcome && x.faults == y.faults &&
                 x.told == y.told && x.late == y.late && x.false_wakes == y.false_wakes) shifted++;
        else {
          printf("script %d check %zu: outcome %d/%d learn %d/%d faults %d/%d told %d/%d missing %d/%d timeouts %u/%u "
                 "late %u/%u false %u/%u step %d/%d base %.3f/%.3f delta %.3f/%.3f\n", i, k, x.outcome, y.outcome, x.learn_n, y.learn_n, x.faults,
                 y.faults, x.told, y.told, x.missing, y.missing, x.timeouts, y.timeouts, x.late, y.late, x.false_wakes,
                 y.false_wakes, x.step, y.step, x.base, y.base, x.delta, y.delta);
          assert(false);
        }
        stop = true;
        break;
      }
      assert(std::isnan(x.base) == std::isnan(y.base));
      if (!std::isnan(x.base)) worst_base = std::max(worst_base, std::fabs(x.base - y.base));
      if (x.outcome != battery::OUT_TIMEOUT && std::fabs(x.delta) < 1000)
        worst_delta = std::max(worst_delta, std::fabs(x.delta - y.delta));
      assert(std::fabs(x.learn_sum - y.learn_sum) < 0.5);
      checks++;
      visits += x.outcome == battery::OUT_WAKE;
      steps += x.outcome == battery::OUT_STEP;
      faults += x.outcome == battery::OUT_TIMEOUT;
      falses += x.outcome == battery::OUT_FALSE;
    }
    if (!stop) {
      assert(a.size() == b.size());
      lates += a.back().late;
      learned += a.back().learn_n == battery::LEARN_N;
    }
  }
  printf("same decisions in %d checks (%d scripts): %d visits, %d steps, %d faults, %d false, %d late, %d learned\n"
         "  left out: %d at a limit, %d learning one check apart; apart by at most %.4f g (baseline), %.4f g (change)\n",
         checks, N, visits, steps, faults, falses, lates, learned, near, shifted, worst_base, worst_delta);
  assert(checks > 100000 && visits > 300 && steps > 300 && faults > 2000 && falses > 500 && lates > 2000 && learned > 300);
  assert(near < N / 50 && shifted < N / 10 && worst_base < 0.05 && worst_delta < 0.05);
  g_coef = 20000, g_tare = 100000;
}

// ---------------------------------------------------------------- whole sleeps

static void test_visit() {
  battery::State &s = battery::state();
  for (bool sps80 : {false, true}) {
    reset_world(sps80, true);
    const int64_t cat_at = g.ns + 600 * 1000000000LL;
    // The scale reads heavier while the HX711s are mostly off.
    g.counts = [&](int, int) { return g_to_counts(5000 + (battery::state().ulp.armed ? 15 : 0) + (g.ns >= cat_at ? 4200 : 0)); };
    battery::Settings set = settings();
    set.sps80 = sps80;
    fall_asleep(5000, set);
    int starts = 0;
    assert(run_until_up(&starts) == Mode::VISIT);
    assert(starts == 1);  // the main CPU slept through every check
    battery::Boot &b = battery::boot();
    assert(std::fabs(b.wake_reading_g - 9215) < 1 && std::fabs(s.cold_off_g - 15) < 0.1 && s.learn_n == 8);
    assert(std::fabs(b.est_warm_g - 5000) < 0.1);
    const double late_s = (g.ns - cat_at) / 1e9;
    printf("%d SPS: cat noticed and awake %.2f s after it came; %u checks, %.1f ms on each, settle %.1f ms, boot %.0f ms\n",
           sps80 ? 80 : 10, late_s, s.st.checks, s.st.sum_awake_us / 1e3 / s.st.slept,
           s.st.sum_ready_us / 1e3 / s.st.checks, b.wake_us / 1e3);
    assert(late_s < 2 + 1 + 0.2 && s.st.visit_wakes == 1 && s.st.false_wakes == 0);
    assert(std::fabs(b.wake_us - 150000.0) < 2000);
    // The HX711s stayed on, and their first reading is a good one.
    assert(!g_off && g_pad[SCK].level == 0 && !g_pad[SCK].rtc_mux && !g_pad[SCK].hold);
    const int ups = g.powerups;
    float c;
    assert(battery::hx_read(&c, 600000) && g.powerups == ups);
    assert(std::fabs(c - g_to_counts(9200)) < 2);  // armed is false by now, so no cold offset
    // ... and the warm-up correction knows how long they have been on.
    assert(b.powered_before_us > 150000 && b.powered_before_us < 1000000);
    assert(battery::warmup_correction_g() < 15 * battery::warmup_share(0.15f));
    // The program is stopped for good.
    assert(!g.ulp_timer);
  }
  printf("visit ok\n");
}

/** The main CPU sleeps after a wake of this kind until the check-in; the ULP's checks read `checks_g`. */
static void sleep_to_check_in(Mode after, bool visit_seen, double checks_g) {
  battery::boot().mode = after;
  battery::boot().visit_seen = visit_seen;
  battery::state().since_hb_ms = 0;
  g.counts = [=](int, int) { return g_to_counts(checks_g); };
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && battery::state().learn_n == battery::LEARN_N);
}

/** A level that still sinks after a visit is no cold offset, whoever makes the checks. */
static void test_offset_only_after_check_in() {
  battery::State &s = battery::state();
  for (bool ulp : {false, true}) {
    reset_world(false, ulp);
    s.cold_off_g = NAN;
    auto is = [&](float offset, float est) {
      return std::fabs(s.cold_off_g - offset) < 0.1 && std::fabs(battery::boot().est_warm_g - est) < 0.2;
    };
    sleep_to_check_in(Mode::VISIT, true, 4986);  // unknown: learned from whatever comes first, until a quiet check-in
    assert(is(-14, 5000));
    sleep_to_check_in(Mode::HEARTBEAT, false, 5006);
    assert(is(6, 5000));
    sleep_to_check_in(Mode::VISIT, true, 4986);
    assert(is(6, 4980));
    sleep_to_check_in(Mode::HEARTBEAT, true, 4986);
    assert(is(6, 4980));
    sleep_to_check_in(Mode::HEARTBEAT, false, 5008);
    assert(is(8, 5000));
  }
  printf("offset only after a check-in ok\n");
}

static void test_heartbeat_and_trace() {
  battery::State &s = battery::state();
  for (uint32_t ms : {1000u, 2000u, 30000u}) {
    reset_world(false, true);
    fall_asleep(5000, settings(ms));
    int64_t t0 = g.ns;
    int starts = 0;
    assert(run_until_up(&starts) == Mode::HEARTBEAT && starts == 1);
    double min = (g.ns - t0) / 60e9;
    assert(min > 59.9 && min < 60.1 && s.st.heartbeats == 1);
    assert(s.st.checks > 3600000 / (ms + 600) * 0.97 && s.st.checks < 3600000 / (ms + 400) * 1.03);
    // A visit does not put the heartbeat off.
    battery::boot().mode = Mode::HEARTBEAT;
    fall_asleep(5000, settings(ms));
    t0 = g.ns;
    const int64_t cat_at = g.ns + 1800 * 1000000000LL;
    g.counts = [=](int, int) { return g_to_counts(g.ns >= cat_at && g.ns < cat_at + 40000000000LL ? 9000 : 5000); };
    assert(run_until_up() == Mode::VISIT);
    g.ns += 60000000000LL;
    fall_asleep(5000, settings(ms));
    assert(run_until_up() == Mode::HEARTBEAT);
    min = (g.ns - t0) / 60e9;
    assert(min > 60.5 && min < 61.6);  // the minute awake is left out, as without the ULP
    // The trace: no check-in on the way, even if one is due first.
    battery::boot().mode = Mode::VISIT;
    s.since_hb_ms = 3000000;
    s.trace_after_ms = 3000000;
    fall_asleep(5000, settings(ms));
    t0 = g.ns;
    starts = 0;
    assert(run_until_up(&starts) == Mode::WARMUP_TRACE && s.trace_after_ms == 0);
    min = (g.ns - t0) / 60e9;
    assert(min > 49.9 && min < 50.6 && starts == 2);  // a look when the check-in was due
  }
  printf("heartbeat and trace ok\n");
}

static void test_fault() {
  battery::State &s = battery::state();
  for (int kind = 0; kind < 3; kind++) {  // a dead cell, a DOUT stuck low, a total out of range
    int full[2], checks[2];
    for (bool ulp : {false, true}) {
      reset_world(false, ulp);
      fall_asleep(5000, settings());
      const int64_t t0 = g.ns;
      if (kind == 0) g.dead = [](int, int c) { return c == 2; };
      if (kind == 1) g.late = [](int, int) { return true; };
      if (kind == 2) g.counts = [](int, int) { return g_to_counts(400000); };
      int n = 0;
      while (g.ns - t0 < 4 * 3600 * 1000000000LL) {
        const Mode m = run_until_up();
        assert(m == Mode::HEARTBEAT && s.fault_told);
        assert(s.missing_mask == (kind == 2 ? 0 : 4));
        n++;
        battery::boot().mode = m;
        fall_asleep(NAN, settings());
      }
      full[ulp] = n, checks[ulp] = s.st.timeouts;
      if (ulp) {
        // Mended: noticed within a minute, and a cat wakes it.
        g.dead = nullptr, g.late = nullptr;
        const int64_t cat_at = g.ns + 120 * 1000000000LL;
        g.counts = [=](int, int) { return g_to_counts(g.ns >= cat_at ? 9000 : 5000); };
        assert(run_until_up() == Mode::VISIT && s.faults_in_row == 0 && g.ns - cat_at < 4 * 1000000000LL);
      }
    }
    printf("fault %d for 4 h: %d full wakes and %d checks, without the ULP %d and %d\n", kind, full[1], checks[1], full[0], checks[0]);
    assert(full[0] == full[1] && std::abs(checks[0] - checks[1]) <= 6);
  }
}

/** The BOOT button, or the timer, at any moment of a check. */
static void test_cut_off() {
  battery::State &s = battery::state();
  // When the 20th check ends, to the nanosecond.
  reset_world(true, true);
  fall_asleep(5000, settings());
  const int64_t slept_at = g.ns;
  int64_t check_end = 0;
  g_after_run = [&] { if (g_battery_ulp.live[g_battery_ulp.cur].checks == 20 && !check_end) check_end = g.ns - slept_at; };
  sleep_through(g.ns + 60 * 1000000000LL);
  assert(check_end > 0);
  int cut = 0, torn_window = 0;
  for (int i = 0; i < 4200; i++) {
    reset_world(true, true);
    battery::Settings set = settings();
    fall_asleep(5000, set);
    // Around the 20th check, which takes some 63 ms.
    int64_t at = g.ns + 20 * 2063400000LL - 70000000 + i * 20000LL;
    g_boot_ns = 1000 + i % 7 * 300;  // stopped as good as at once
    if (i >= 4000) {  // while it writes down the results: every 50 ns of the last 10 us
      g_boot_ns = 0;
      at = g.ns + check_end - 9000 + (i - 4000) * 50;
    }
    const int cause = sleep_through(at);
    assert(cause == ESP_SLEEP_WAKEUP_EXT1);
    cut += g_pad[SCK].level == 0 || g_chip[0].bit > 1;  // powered up, or halfway through the bits
    const uint32_t done = g_battery_ulp.live[g_battery_ulp.cur].checks;
    if (i >= 4000) torn_window += done == 19 && g_battery_ulp.live[g_battery_ulp.cur ^ 1].checks == 20;
    assert(start(cause) == Mode::MAINTENANCE && !g.sleeping);
    assert(s.st.checks == done && s.st.slept == done && s.st.timeouts == 0 && s.st.late_reads == 0);
    assert(std::fabs(s.base_g - 5000) < 0.01);
    // The first reading afterwards is a proper one.
    float c;
    assert(battery::hx_read(&c, 600000) && std::fabs(c - g_to_counts(5000)) < 2);
  }
  assert(torn_window > 0);
  printf("cut off at 4200 moments, %d of them within a check: nothing torn, next reading good\n", cut);
  assert(cut > 1000 && cut < 4200);
  // The same with the timer, after which the main CPU makes the check.
  cut = 0;
  for (int i = 0; i < 1000; i++) {
    reset_world(true, true);
    battery::Settings set = settings();
    fall_asleep(5000, set);
    g.timer_us = 20 * 2063400ULL - 70000 + i * 80ULL;
    s.sleep_target_tick = rtc_time_get() + rtc_time_us_to_slowclk(g.timer_us, CAL);
    g_boot_ns = 1000 + i % 7 * 300;
    const int cause = sleep_through();
    cut += g_pad[SCK].level == 0;
    const uint32_t before = g_battery_ulp.live[g_battery_ulp.cur].checks;
    assert(start(cause) == Mode::CHECK && g.sleeping && s.st.checks == before + 1);
    assert(s.st.timeouts == 0 && s.st.false_wakes == 0 && std::fabs(s.base_g - 5000) < 0.01);
    assert(s.st.slept == before);  // the ULP's figures stay the ULP's
  }
  assert(cut > 250);
  printf("cut off by the timer ok (%d within a check)\n", cut);
}

static void test_trouble() {
  battery::State &s = battery::state();
  // The ULP never runs: the main CPU finds out at the heartbeats, and checks itself from the third on.
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.ulp_dead = true;
  for (int i = 0; i < 3; i++) {
    assert(s.ulp.failed == i);
    assert(run_until_up() == Mode::HEARTBEAT && s.ulp.silent == (uint32_t) i + 1);
    battery::boot().mode = Mode::HEARTBEAT;
    fall_asleep(5000, settings());
  }
  int starts = 0;
  const int64_t cat_at = g.ns + 60 * 1000000000LL;
  g.counts = [=](int, int) { return g_to_counts(g.ns >= cat_at ? 9000 : 5000); };
  assert(run_until_up(&starts) == Mode::VISIT && starts > 20 && !g.ulp_timer);
  // It crashes: a check by the main CPU each time, then the same.
  reset_world(false, true);
  fall_asleep(5000, settings());
  for (int i = 1; i <= 3; i++) {
    g.ulp_timer = false;
    g.ns += 1000000000;
    deep_sleep_pads();
    assert(start(ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG) == Mode::CHECK && g.sleeping);
    assert(s.ulp.traps == (uint32_t) i && s.ulp.failed == i);
  }
  assert(!g.ulp_timer && g.timer_us == 2000000);
  // One crash, and it is stuck: it is reset before it is started again, and sees the next
  // cat. The same if the main CPU stays up for a heartbeat in between.
  for (bool heartbeat : {false, true}) {
    reset_world(false, true);
    fall_asleep(5000, settings());
    g.ulp_timer = false;
    g.ulp_stuck = true;
    g.ns += 1000000000;
    if (heartbeat) s.since_hb_ms = 3600000;
    deep_sleep_pads();
    assert(start(ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG) == (heartbeat ? Mode::HEARTBEAT : Mode::CHECK));
    if (heartbeat) {
      battery::boot().mode = Mode::HEARTBEAT;
      fall_asleep(5000, settings());
    }
    const int64_t cat = g.ns + 60 * 1000000000LL;
    g.counts = [=](int, int) { return g_to_counts(g.ns >= cat && g.ns < cat + 180 * 1000000000LL ? 9000 : 5000); };
    assert(run_until_up() == Mode::VISIT && g.ns < cat + 10 * 1000000000LL);
    assert(g.ulp_resets == 1 && s.ulp.traps == 1 && s.ulp.silent == 0 && s.ulp.failed == 0);
  }
  // Checks in between make it whole again.
  reset_world(false, true);
  s.ulp.failed = 2;
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.ulp.failed == 0);
  // The main CPU doesn't hear the first two calls: it is called again.
  reset_world(false, true);
  g_lose_wakes = 2;
  fall_asleep(5000, settings());
  g.counts = [n = g.powerups](int up, int) { return g_to_counts(up > n + 5 ? 9000 : 5000); };
  assert(run_until_up() == Mode::VISIT && g_lose_wakes == 0 && s.st.checks == 6 && s.st.visit_wakes == 1);
  // It never hears any: the main CPU makes the checks after the first missed cat,
  // though quiet sleeps with good checks came before and would come after it.
  reset_world(false, true);
  g_lose_wakes = 1 << 30;
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.ulp.failed == 0);  // nothing to report yet
  battery::boot().mode = Mode::HEARTBEAT;
  fall_asleep(5000, settings());
  int64_t from = g.ns + 600 * 1000000000LL;
  g.counts = [&from](int, int) { return g_to_counts(g.ns >= from && g.ns < from + 180 * 1000000000LL ? 9000 : 5000); };
  // Missed. Found out at the heartbeat; nobody is there by then, so that is no visit.
  assert(run_until_up() == Mode::HEARTBEAT && g.ns > from + 180 * 1000000000LL);
  battery::boot().mode = Mode::HEARTBEAT;
  assert(s.ulp.failed >= battery::ulp::GIVE_UP_AFTER && s.ulp.silent == 1);
  from = g.ns + 600 * 1000000000LL;
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::VISIT && g.ns < from + 10 * 1000000000LL && !g.ulp_timer);
  // The same with the cat still there at the heartbeat: it is seen, but the ULP stays given up.
  reset_world(false, true);
  g_lose_wakes = 1 << 30;
  fall_asleep(5000, settings());
  from = g.ns + 3000 * 1000000000LL;
  g.counts = [&from](int, int) { return g_to_counts(g.ns >= from ? 9000 : 5000); };
  assert(run_until_up() == Mode::VISIT && s.ulp.failed >= battery::ulp::GIVE_UP_AFTER);
  g_lose_wakes = 0;
  // The heartbeat comes just after the call, or the call is heard late: no failure.
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.timer_us = 15000000;
  s.sleep_target_tick = rtc_time_get() + rtc_time_us_to_slowclk(g.timer_us, CAL);
  g.counts = [n = g.powerups](int up, int) { return g_to_counts(up > n + 3 ? 9000 : 5000); };
  assert(run_until_up() == Mode::VISIT && s.ulp.failed == 0 && s.ulp.silent == 0);
  g_lose_wakes = 8;
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::VISIT && g_lose_wakes == 0 && s.ulp.failed == 0);
  // A firmware that doesn't know about the ULP: the program ends by itself, and leaves the pins alone.
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.main_awake_from = g.ns;
  const int ups = g.powerups;
  int runs = 0;
  while (g.ulp_timer) {
    g.ns += 2000000000;
    battery_ulp_run(&g_battery_ulp);
    runs++;
  }
  assert(runs == BATTERY_ULP_ORPHAN_RUNS && g.powerups == ups);
  // ... and at once if its memory isn't what it left there.
  g.ulp_timer = true;
  g_battery_ulp.layout = 0x12345678;
  battery_ulp_run(&g_battery_ulp);
  assert(!g.ulp_timer);
  // Calibrations and settings beyond its numbers: the main CPU checks.
  for (int i = 0; i < 4; i++) {
    reset_world(false, true);
    battery::Settings set = settings();
    if (i == 0) set.trim[1] = 200;
    if (i == 1) set.cal_coef = 5e8f;
    if (i == 2) set.interval_ms = 90000;
    if (i == 3) set.wake_g = NAN;
    fall_asleep(5000, set);
    assert(!g.ulp_timer && g.timer_us == set.interval_ms * 1000ULL);
  }
  // A reset with the ULP still running.
  reset_world(false, true);
  fall_asleep(5000, settings());
  s.magic = 0;
  assert(start(ESP_SLEEP_WAKEUP_UNDEFINED) == Mode::MAINTENANCE && !g.ulp_timer && g_pad[SCK].level == 0);
  printf("trouble ok\n");
}

/** Conversions that keep ending within the reads: read again, never believed. */
static void test_late_samples() {
  battery::State &s = battery::state();
  for (bool ulp : {false, true}) {
    reset_world(true, ulp);
    std::mt19937 rng(7);
    g.late = [&](int, int) { return rng() % 4 == 0; };
    fall_asleep(5000, settings());
    assert(run_until_up() == Mode::HEARTBEAT);
    printf("%s: %u late samples in %u checks\n", ulp ? "ULP" : "main CPU", s.st.late_reads, s.st.checks);
    assert(s.st.late_reads > s.st.checks / 3 && s.st.timeouts == 0 && s.st.false_wakes == 0 && s.st.visit_wakes == 0);
    assert(std::fabs(s.base_g - 5000) < 0.01);
  }
}

// ---------------------------------------------------------------- a ULP that runs, but misreads the scale

static const int64_t SEC = 1000000000LL;

/** It sees no data at all: the main CPU does, takes over, and no cat is missed. */
static void test_ulp_blind() {
  battery::State &s = battery::state();
  for (int cat_after_s : {0, 1, 5, 60, 600}) {
    reset_world(false, true);
    g.dead = [](int, int) { return ulp_reads(); };
    const int64_t cat = g.ns + cat_after_s * SEC;
    g.counts = [=](int, int) { return g_to_counts(g.ns >= cat ? 9000 : 5000); };
    fall_asleep(5000, settings());
    assert(run_until_up() == Mode::VISIT && g.ns < cat + 6 * SEC);
    if (cat_after_s >= 60) assert(s.ulp.failed >= battery::ulp::GIVE_UP_AFTER && s.ulp.wrong == 3 && !g.ulp_timer);
  }
  printf("ULP blind ok\n");
}

/** It reads 300 g off: no string of full wakes, and cats are still seen. */
static void test_ulp_off() {
  battery::State &s = battery::state();
  for (double off : {300.0, -300.0, 40000.0}) {  // the last is out of the scale's range
    reset_world(false, true);
    g.counts = [=](int, int) { return g_to_counts(5000 + (ulp_reads() ? off : 0)); };
    fall_asleep(5000, settings());
    const int64_t t0 = g.ns;
    assert(run_until_up() == Mode::HEARTBEAT && g.ns > t0 + 3590 * SEC);
    assert(s.ulp.failed >= battery::ulp::GIVE_UP_AFTER && s.st.visit_wakes == 0 && std::fabs(s.base_g - 5000) < 1);
    battery::boot().mode = Mode::HEARTBEAT;
    fall_asleep(5000, settings());
    const int64_t cat = g.ns + 60 * SEC;
    g.counts = [=](int, int) { return g_to_counts((g.ns >= cat ? 9000 : 5000) + (ulp_reads() ? off : 0)); };
    assert(run_until_up() == Mode::VISIT && g.ns < cat + 4 * SEC);
  }
  printf("ULP off ok\n");
}

/** It reads the same whatever is on the scale: found out at the first lasting change. */
static void test_ulp_frozen() {
  battery::State &s = battery::state();
  reset_world(false, true);
  double level = 5000;
  g.counts = [&](int, int) { return g_to_counts(ulp_reads() ? 5000 : level); };
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.ulp.failed == 0);  // nothing to tell by
  battery::boot().mode = Mode::HEARTBEAT;
  level = 4800;  // scooped
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::VISIT && s.ulp.failed == 1);  // at the next check-in
  s.since_hb_ms = 0;  // which would follow at once
  fall_asleep(4800, settings());
  const int64_t cat = g.ns + 60 * SEC;
  g.counts = [=](int, int) { return g_to_counts(ulp_reads() ? 5000 : g.ns >= cat ? 9000 : 4800); };
  assert(run_until_up() == Mode::VISIT && g.ns < cat + 4 * SEC && s.ulp.failed >= battery::ulp::GIVE_UP_AFTER);
  printf("ULP frozen ok\n");
}

/** Given up for misreading, it is tried again: a day later, and later each time it is still wrong. */
static void test_ulp_retry() {
  battery::State &s = battery::state();
  const int64_t DAY = 24 * 3600 * SEC;
  auto check_ins_until = [&](int64_t t, bool stop_on_ulp) {
    while (g.ns < t && !(stop_on_ulp && s.ulp.failed < battery::ulp::GIVE_UP_AFTER)) {
      assert(run_until_up() == Mode::HEARTBEAT);
      battery::boot().mode = Mode::HEARTBEAT;
      fall_asleep(5000, settings());
    }
  };
  for (bool mended : {true, false}) {
    reset_world(false, true);
    bool off = true;
    g.counts = [&](int, int) { return g_to_counts(5000 + (off && ulp_reads() ? 300 : 0)); };
    fall_asleep(5000, settings());
    const int64_t t0 = g.ns;
    check_ins_until(t0 + 23 * 3600 * SEC, false);
    assert(s.ulp.failed == battery::ulp::GIVE_UP_AFTER && s.ulp.wrong == 3 && s.ulp.retries == 0);
    off = !mended;
    check_ins_until(t0 + DAY + 3 * 3600 * SEC, false);
    assert(s.ulp.retries == 1 && s.st.visit_wakes == 0);
    if (mended) {
      assert(s.ulp.failed == 0 && s.ulp.wrong == 3 && g.ulp_timer);
    } else {
      assert(s.ulp.failed == battery::ulp::GIVE_UP_AFTER && s.ulp.wrong == 4);  // one wrong check was enough
      check_ins_until(t0 + 2 * DAY + 20 * 3600 * SEC, false);
      assert(s.ulp.retries == 1);
      check_ins_until(t0 + 3 * DAY + 4 * 3600 * SEC, false);
      assert(s.ulp.retries == 2 && s.ulp.wrong == 5);
    }
    const int64_t cat = g.ns + 60 * SEC;
    g.counts = [&, cat](int, int) { return g_to_counts((g.ns >= cat ? 9000 : 5000) + (off && ulp_reads() ? 300 : 0)); };
    assert(run_until_up() == Mode::VISIT && g.ns < cat + 6 * SEC);
  }
  // Not one whose calls nobody hears: each try could miss a cat.
  reset_world(false, true);
  s.ulp.failed = battery::ulp::GIVE_UP_AFTER;
  fall_asleep(5000, settings());
  check_ins_until(g.ns + 2 * DAY, false);
  assert(s.ulp.failed == battery::ulp::GIVE_UP_AFTER && s.ulp.retries == 0);
  printf("ULP tried again ok\n");
}

/** A real fault, reported once. Mended, but the ULP stays blind: found out at the check-ins. */
static void test_ulp_blind_after_fault() {
  battery::State &s = battery::state();
  reset_world(false, true);
  bool broken = true;
  g.dead = [&](int, int c) { return c == 2 && (broken || ulp_reads()); };
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.fault_told && s.ulp.failed == 0);  // both see it
  broken = false;
  battery::boot().mode = Mode::HEARTBEAT;
  fall_asleep(NAN, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.ulp.failed == 1);
  battery::boot().mode = Mode::HEARTBEAT;
  fall_asleep(5000, settings());
  const int64_t cat = g.ns + 60 * SEC;
  g.counts = [=](int, int) { return g_to_counts(g.ns >= cat ? 9000 : 5000); };
  assert(run_until_up() == Mode::VISIT && g.ns < cat + 4 * SEC && s.ulp.failed >= battery::ulp::GIVE_UP_AFTER);
  printf("ULP blind after a fault ok\n");
}

/** A bump gone before the main CPU looks is no reason to give the ULP up. */
static void test_ulp_bump() {
  battery::State &s = battery::state();
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.counts = [n = g.powerups](int up, int) { return g_to_counts(up == n + 10 && ulp_reads() ? 5200 : 5000); };
  const int64_t t0 = g.ns;
  assert(run_until_up() == Mode::HEARTBEAT && g.ns > t0 + 3590 * SEC);  // no full wake for it
  assert(s.st.visit_wakes == 0 && s.st.false_wakes == 1);
  assert(s.ulp.failed == 0 && s.st.checks > 1000);  // the check-in's own reading agreed with the ULP's
  battery::boot().mode = Mode::HEARTBEAT;
  fall_asleep(5000, settings());
  assert(g.ulp_timer);
  printf("ULP bump ok\n");
}

/** A change of 30-99 g that lasts, while the ULP checks. */
static void test_step() {
  battery::State &s = battery::state();
  for (double step : {-60.0, 45.0}) {
    reset_world(false, true);
    int64_t at = g.ns + 600 * SEC;
    g.counts = [&](int, int) { return g_to_counts(5000 + (g.ns >= at ? step : 0)); };
    fall_asleep(5000, settings());
    int starts = 0;
    assert(run_until_up(&starts) == Mode::VISIT && starts == 1 && battery::boot().step && s.st.visit_wakes == 1);
    assert(g.ns > at + 10 * SEC && g.ns < at + 20 * SEC && s.ulp.failed == 0 && s.ulp.wrong == 0);
    assert(std::fabs(battery::boot().wake_reading_g - (5000 + step)) < 1 && std::fabs(battery::boot().est_warm_g - 5000) < 1);
    assert(!g_off && g_pad[SCK].level == 0);  // the HX711s stayed on
  }
  // Gone when the main CPU looks: no full wake, and nobody is blamed.
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.counts = [n = g.powerups](int up, int) { return g_to_counts(up > n + 10 && up <= n + 10 + battery::STEP_CHECKS && ulp_reads() ? 5060 : 5000); };
  const int64_t t0 = g.ns;
  assert(run_until_up() == Mode::HEARTBEAT && g.ns > t0 + 3590 * SEC);
  assert(s.st.visit_wakes == 0 && s.ulp.wrong == 0 && s.ulp.failed == 0);
  // A ULP that reads a little off all the time gets no more than that either.
  for (double bias : {40.0, -60.0, 90.0}) {
    reset_world(false, true);
    fall_asleep(5000, settings());
    g.counts = [=, from = g.ns + 600 * SEC](int, int) { return g_to_counts(5000 + (g.ns >= from && ulp_reads() ? bias : 0)); };
    int starts = 0;
    assert(run_until_up(&starts) == Mode::HEARTBEAT && s.st.visit_wakes == 0);
    assert(starts <= battery::STEP_WAKES + 1);
  }
  // A cat that steps on just then is a visit, and no mistake of the ULP's.
  reset_world(false, true);
  fall_asleep(5000, settings());
  g.counts = [from = g.ns + 600 * SEC](int, int) { return g_to_counts(g.ns < from ? 5000 : ulp_reads() ? 5060 : 9200); };
  assert(run_until_up() == Mode::VISIT && !battery::boot().step && s.ulp.failed == 0 && s.ulp.wrong == 0);
  // No more than so many between check-ins, though the scale never settles.
  reset_world(false, true);
  g.counts = [](int, int) { return g_to_counts(5000 + (g.ns / (100 * SEC) & 1 ? 60 : 0)); };
  fall_asleep(5000, settings());
  int woke = 0;
  while (run_until_up() == Mode::VISIT) {
    woke++;
    fall_asleep((float) (5000 + (g.ns / (100 * SEC) & 1 ? 60 : 0)), settings());
  }
  assert(woke == battery::STEP_WAKES && s.step_wakes == battery::STEP_WAKES);
  // Not while the warm-up trace waits.
  reset_world(false, true);
  s.trace_after_ms = 3000000;
  g.counts = [from = g.ns + 600 * SEC](int, int) { return g_to_counts(g.ns >= from ? 4940 : 5000); };
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::WARMUP_TRACE);
  printf("step ok\n");
}

/** A cell that was reported and works again isn't named at the next check-in. */
static void test_mended() {
  battery::State &s = battery::state();
  reset_world(false, true);
  g.dead = [](int, int c) { return c == 2; };
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT && s.missing_mask == 4);
  battery::boot().mode = Mode::HEARTBEAT;
  fall_asleep(NAN, settings());
  g.dead = nullptr;
  assert(run_until_up() == Mode::HEARTBEAT && s.missing_mask == 0);
  printf("mended ok\n");
}

static uint32_t g_guard_ms;
static void test_probation() {
  battery::State &s = battery::state();
  reset_world(false, true);
  battery::sleep_watchdog() = [](uint32_t ms) { g_guard_ms = ms; };
  fall_asleep(5000, settings());
  assert(g.timer_us == 600000000 && g_guard_ms == 600000 + 150000 + 60000);
  int starts = 0;
  assert(run_until_up(&starts) == Mode::HEARTBEAT && starts == 6);
  // The longest check-in interval without it: 12 h, more than the watchdog could count.
  battery::sleep_watchdog() = nullptr;
  battery::Settings set = settings();
  set.heartbeat_s = 43200;
  s.since_hb_ms = 0;
  assert(battery::ulp::main_sleep_ms([&] { battery::State x = s; x.set = set; return x; }(), false) == 43200000);
  // On trial nothing sleeps.
  battery::on_trial() = true;
  assert(start(ESP_SLEEP_WAKEUP_ULP) == Mode::MAINTENANCE);
  battery::on_trial() = false;
  printf("probation ok\n");
}

static void test_report() {
  reset_world(false, true);
  fall_asleep(5000, settings());
  assert(run_until_up() == Mode::HEARTBEAT);
  battery::State &s = battery::state();
  battery::CheckIn c{};
  c.project = "0123456789012345678901234567890";
  c.fw = c.ota_send = "ffffffff";
  c.ota_result = "went_back";
  c.ota_reason = "download";
  c.pending = INT32_MIN;
  c.at = c.heartbeat_s = c.chip = c.slot = UINT32_MAX;
  static char js[battery::STATS_LEN];
  battery::stats_json(js, sizeof js, 3.9f, 80, 0, -60, c);
  assert(strstr(js, "\"checker\":\"ulp\",\"ulp_traps\":0,\"ulp_silent\":0,\"ulp_wrong\":0}") && strstr(js, "\"boot_avg_ms\":150."));
  const float F = -3.4e38f;
  s.base_g = s.warm_g = s.cold_off_g = battery::boot().wake_reading_g = s.set.wake_g = F;
  memset(&s.st, 0xFF, sizeof s.st);
  s.st.slept = 1;
  s.ulp.traps = s.ulp.silent = s.ulp.wrong = UINT32_MAX;
  s.ulp.timed_wakes = 1;
  s.set.interval_ms = UINT32_MAX;
  c.waste_g = c.litter_kg = c.visits = c.deep_clean_days = F;
  c.litter_full_kg = -F;
  c.deep_clean_due = UINT32_MAX;
  c.cat_name[0] = c.cat_name[1] = "0123456789012345678901234567890";
  c.cat_kg[0] = c.cat_kg[1] = -F;
  c.box_g = c.lid_g = -F;
  c.scale_kg = F;
  c.set_id = c.clean_id = "ffffffff";
  c.set_result = c.clean_result = "applied";
  c.chip_temp_c = c.measured_box_g = F;
  battery::stats_json(js, sizeof js, F, F, F, F, c);
  printf("longest stats: %zu of %zu bytes\n", strlen(js), sizeof js);
  assert(js[strlen(js) - 1] == '}' && strstr(js, "ulp_wrong") && strlen(js) < sizeof js - 1);
}

int main() {
  printf("shared with the ULP: %zu bytes (settings %zu, two sets of results of %zu, log %zu); State %zu\n",
         sizeof(battery_ulp_shared_t), sizeof(battery_ulp_cfg_t), sizeof(battery_ulp_live_t), sizeof(battery_ulp_timing_t) * BATTERY_ULP_RING,
         sizeof(battery::State));
  // BATTERY_TEST=<name>: only that one, to run them side by side.
  const char *only = getenv("BATTERY_TEST");
  int ran = 0;
  auto run = [&](const char *name, void (*test)()) {
    if (only && strcmp(only, name)) return;
    test();
    ran++;
  };
#define RUN(name) run(#name, test_##name)
  RUN(visit);
  RUN(heartbeat_and_trace);
  RUN(offset_only_after_check_in);
  RUN(fault);
  RUN(cut_off);
  RUN(trouble);
  RUN(late_samples);
  RUN(ulp_blind);
  RUN(ulp_off);
  RUN(ulp_frozen);
  RUN(ulp_blind_after_fault);
  RUN(ulp_retry);
  RUN(ulp_bump);
  RUN(step);
  RUN(mended);
  RUN(probation);
  RUN(report);
  RUN(same_decisions);
  assert(ran > 0);
  printf("ALL OK\n");
}
